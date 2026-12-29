#include "MobaArenaCli.h"
#include "Misc/Parse.h"

namespace
{
	FString DecodeUriComponent(const FString& Encoded)
	{
		TArray<uint8> Bytes;
		Bytes.Reserve(Encoded.Len());
		for (int32 i = 0; i < Encoded.Len(); ++i)
		{
			const TCHAR Ch = Encoded[i];
			if (Ch == TEXT('+'))
			{
				Bytes.Add(static_cast<uint8>(' '));
			}
			else if (Ch == TEXT('%') && i + 2 < Encoded.Len()
				&& FChar::IsHexDigit(Encoded[i + 1]) && FChar::IsHexDigit(Encoded[i + 2]))
			{
				const uint8 Hi = static_cast<uint8>(FParse::HexDigit(Encoded[i + 1]));
				const uint8 Lo = static_cast<uint8>(FParse::HexDigit(Encoded[i + 2]));
				Bytes.Add(static_cast<uint8>((Hi << 4) | Lo));
				i += 2;
			}
			else
			{
				FTCHARToUTF8 Conv(&Ch, 1);
				Bytes.Append(reinterpret_cast<const uint8*>(Conv.Get()), Conv.Length());
			}
		}
		Bytes.Add(0);
		return FString(UTF8_TO_TCHAR(reinterpret_cast<const ANSICHAR*>(Bytes.GetData())));
	}

	FString StripSurroundingQuotes(const FString& InValue)
	{
		FString Trimmed = InValue.TrimStartAndEnd();
		if (Trimmed.Len() >= 2
			&& ((Trimmed.StartsWith(TEXT("\"")) && Trimmed.EndsWith(TEXT("\"")))
				|| (Trimmed.StartsWith(TEXT("'")) && Trimmed.EndsWith(TEXT("'")))))
		{
			return Trimmed.Mid(1, Trimmed.Len() - 2).TrimStartAndEnd();
		}
		return Trimmed;
	}

	bool IsValidHostPort(const FString& Candidate)
	{
		int32 ColonIndex = INDEX_NONE;
		if (!Candidate.FindLastChar(TEXT(':'), ColonIndex) || ColonIndex <= 0 || ColonIndex >= Candidate.Len() - 1)
		{
			return false;
		}

		const FString Host = Candidate.Left(ColonIndex);
		const FString PortStr = Candidate.Mid(ColonIndex + 1);

		for (const TCHAR Ch : Host)
		{
			if (FChar::IsWhitespace(Ch) || Ch == TEXT('/') || Ch == TEXT('?'))
			{
				return false;
			}
		}

		if (!PortStr.IsNumeric())
		{
			return false;
		}

		const int32 Port = FCString::Atoi(*PortStr);
		return Port >= 1 && Port <= 65535;
	}

	void ParseUriQueryParams(const FString& QueryString, FMobaArenaLaunchConfig& OutConfig)
	{
		TArray<FString> Pairs;
		QueryString.ParseIntoArray(Pairs, TEXT("&"), true);
		for (const FString& Pair : Pairs)
		{
			FString Key;
			FString Val;
			if (!Pair.Split(TEXT("="), &Key, &Val))
			{
				continue;
			}
			Key = Key.TrimStartAndEnd();
			Val = DecodeUriComponent(Val.TrimStartAndEnd());

			if ((Key.Equals(TEXT("server"), ESearchCase::IgnoreCase) || Key.Equals(TEXT("addr"), ESearchCase::IgnoreCase))
				&& IsValidHostPort(Val))
			{
				OutConfig.ServerAddress = Val;
				OutConfig.bHasServerAddressArg = true;
				OutConfig.bAutoConnect = true;
			}
			else if (Key.Equals(TEXT("bots"), ESearchCase::IgnoreCase) && Val.IsNumeric())
			{
				OutConfig.InitialBots = FMath::Clamp(FCString::Atoi(*Val), 0, 10);
				OutConfig.bHasBotsArg = true;
			}
			else if ((Key.Equals(TEXT("name"), ESearchCase::IgnoreCase) || Key.Equals(TEXT("pilot"), ESearchCase::IgnoreCase))
				&& !Val.IsEmpty())
			{
				OutConfig.PlayerName = Val;
				OutConfig.bHasPlayerNameArg = true;
			}
		}
	}

	bool TryApplyUri(const FString& RawToken, FMobaArenaLaunchConfig& OutConfig)
	{
		const FString Token = StripSurroundingQuotes(RawToken);
		FString Remainder;
		if (Token.StartsWith(TEXT("popgun-moba://"), ESearchCase::IgnoreCase))
		{
			Remainder = Token.Mid(14);
		}
		else if (Token.StartsWith(TEXT("popgun-rift://"), ESearchCase::IgnoreCase))
		{
			Remainder = Token.Mid(14);
		}
		else if (Token.StartsWith(TEXT("popgun://"), ESearchCase::IgnoreCase))
		{
			Remainder = Token.Mid(9);
		}
		else
		{
			return false;
		}

		if (Remainder.StartsWith(TEXT("connect/"), ESearchCase::IgnoreCase))
		{
			Remainder = Remainder.Mid(8);
		}

		FString QueryPart;
		int32 QueryIndex = INDEX_NONE;
		if (Remainder.FindChar(TEXT('?'), QueryIndex))
		{
			QueryPart = Remainder.Mid(QueryIndex + 1);
			Remainder = Remainder.Left(QueryIndex);
		}

		int32 SlashIndex = INDEX_NONE;
		if (Remainder.FindChar(TEXT('/'), SlashIndex))
		{
			Remainder = Remainder.Left(SlashIndex);
		}

		if (IsValidHostPort(Remainder))
		{
			OutConfig.ServerAddress = Remainder;
			OutConfig.bHasServerAddressArg = true;
			OutConfig.bAutoConnect = true;
		}

		if (!QueryPart.IsEmpty())
		{
			ParseUriQueryParams(QueryPart, OutConfig);
		}

		return OutConfig.bHasServerAddressArg;
	}

	bool TryConsumeKeyValuePrefix(const FString& Token, const TCHAR* Prefix, FString& OutValue)
	{
		const int32 PrefixLen = FCString::Strlen(Prefix);
		if (Token.StartsWith(Prefix, ESearchCase::IgnoreCase))
		{
			OutValue = StripSurroundingQuotes(Token.Mid(PrefixLen));
			return true;
		}
		return false;
	}
}

FMobaArenaLaunchConfig ParseMobaArenaCommandLine(const TCHAR* CommandLine)
{
	FMobaArenaLaunchConfig Config;
	if (!CommandLine || !*CommandLine)
	{
		return Config;
	}

	TArray<FString> Tokens;
	const TCHAR* Stream = CommandLine;
	FString Token;
	while (FParse::Token(Stream, Token, false))
	{
		Tokens.Add(Token);
	}

	for (int32 Index = 0; Index < Tokens.Num(); ++Index)
	{
		const FString& Current = Tokens[Index];
		FString Extracted;

		if (TryApplyUri(Current, Config))
		{
			continue;
		}

		if (TryConsumeKeyValuePrefix(Current, TEXT("--popgun-url="), Extracted)
			|| TryConsumeKeyValuePrefix(Current, TEXT("-popgun-url="), Extracted))
		{
			TryApplyUri(Extracted, Config);
			continue;
		}

		if ((Current.Equals(TEXT("--popgun-url"), ESearchCase::IgnoreCase)
			|| Current.Equals(TEXT("-popgun-url"), ESearchCase::IgnoreCase)) && Index + 1 < Tokens.Num())
		{
			TryApplyUri(Tokens[++Index], Config);
			continue;
		}

		if (Current.Equals(TEXT("--autoconnect"), ESearchCase::IgnoreCase)
			|| Current.Equals(TEXT("-autoconnect"), ESearchCase::IgnoreCase))
		{
			Config.bAutoConnect = true;
			continue;
		}

		if (TryConsumeKeyValuePrefix(Current, TEXT("--popgun-screenshot="), Extracted)
			|| TryConsumeKeyValuePrefix(Current, TEXT("-popgun-screenshot="), Extracted))
		{
			Config.ScreenshotPath = Extracted;
			continue;
		}

		if (TryConsumeKeyValuePrefix(Current, TEXT("--popgun-shot-delay="), Extracted)
			|| TryConsumeKeyValuePrefix(Current, TEXT("-popgun-shot-delay="), Extracted))
		{
			Config.ScreenshotDelaySec = FMath::Clamp(FCString::Atof(*Extracted), 0.2f, 60.0f);
			continue;
		}

		if (TryConsumeKeyValuePrefix(Current, TEXT("--server="), Extracted)
			|| TryConsumeKeyValuePrefix(Current, TEXT("-server="), Extracted))
		{
			if (IsValidHostPort(Extracted))
			{
				Config.ServerAddress = Extracted;
				Config.bHasServerAddressArg = true;
			}
			continue;
		}

		if ((Current.Equals(TEXT("--server"), ESearchCase::IgnoreCase)
			|| Current.Equals(TEXT("-server"), ESearchCase::IgnoreCase)) && Index + 1 < Tokens.Num())
		{
			const FString Value = StripSurroundingQuotes(Tokens[++Index]);
			if (IsValidHostPort(Value))
			{
				Config.ServerAddress = Value;
				Config.bHasServerAddressArg = true;
			}
			continue;
		}

		if (TryConsumeKeyValuePrefix(Current, TEXT("--bots="), Extracted)
			|| TryConsumeKeyValuePrefix(Current, TEXT("-bots="), Extracted))
		{
			if (Extracted.IsNumeric())
			{
				Config.InitialBots = FMath::Clamp(FCString::Atoi(*Extracted), 0, 10);
				Config.bHasBotsArg = true;
			}
			continue;
		}

		if ((Current.Equals(TEXT("--bots"), ESearchCase::IgnoreCase)
			|| Current.Equals(TEXT("-bots"), ESearchCase::IgnoreCase)) && Index + 1 < Tokens.Num())
		{
			const FString Value = StripSurroundingQuotes(Tokens[++Index]);
			if (Value.IsNumeric())
			{
				Config.InitialBots = FMath::Clamp(FCString::Atoi(*Value), 0, 10);
				Config.bHasBotsArg = true;
			}
			continue;
		}

		if (TryConsumeKeyValuePrefix(Current, TEXT("--name="), Extracted)
			|| TryConsumeKeyValuePrefix(Current, TEXT("-name="), Extracted))
		{
			if (!Extracted.IsEmpty())
			{
				Config.PlayerName = Extracted;
				Config.bHasPlayerNameArg = true;
			}
			continue;
		}

		if ((Current.Equals(TEXT("--name"), ESearchCase::IgnoreCase)
			|| Current.Equals(TEXT("-name"), ESearchCase::IgnoreCase)) && Index + 1 < Tokens.Num())
		{
			const FString Value = StripSurroundingQuotes(Tokens[++Index]);
			if (!Value.IsEmpty())
			{
				Config.PlayerName = Value;
				Config.bHasPlayerNameArg = true;
			}
			continue;
		}
	}

	return Config;
}
