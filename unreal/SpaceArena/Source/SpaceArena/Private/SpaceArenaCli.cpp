#include "SpaceArenaCli.h"
#include "Misc/Parse.h"

namespace
{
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

	bool TryExtractUriServer(const FString& Token, FString& OutAddress)
	{
		FString Remainder;
		if (Token.StartsWith(TEXT("popgun-unreal://"), ESearchCase::IgnoreCase))
		{
			Remainder = Token.Mid(16);
		}
		else if (Token.StartsWith(TEXT("popgun://"), ESearchCase::IgnoreCase))
		{
			Remainder = Token.Mid(9);
		}
		else
		{
			return false;
		}

		int32 QueryIndex = INDEX_NONE;
		if (Remainder.FindChar(TEXT('?'), QueryIndex))
		{
			Remainder = Remainder.Left(QueryIndex);
		}

		while (Remainder.EndsWith(TEXT("/")))
		{
			Remainder.LeftChopInline(1);
		}

		if (!IsValidHostPort(Remainder))
		{
			return false;
		}

		OutAddress = Remainder;
		return true;
	}
}

FSpaceArenaLaunchConfig ParseSpaceArenaCommandLine(const TCHAR* CommandLine)
{
	FSpaceArenaLaunchConfig Config;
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

		FString UriAddress;
		if (TryExtractUriServer(Current, UriAddress))
		{
			Config.ServerAddress = UriAddress;
			continue;
		}

		if (Current.StartsWith(TEXT("--server="), ESearchCase::IgnoreCase))
		{
			const FString Value = Current.Mid(9).TrimStartAndEnd();
			if (IsValidHostPort(Value))
			{
				Config.ServerAddress = Value;
			}
			continue;
		}

		if (Current.Equals(TEXT("--server"), ESearchCase::IgnoreCase) && Index + 1 < Tokens.Num())
		{
			const FString Value = Tokens[++Index].TrimStartAndEnd();
			if (IsValidHostPort(Value))
			{
				Config.ServerAddress = Value;
			}
			continue;
		}

		if (Current.StartsWith(TEXT("--bots="), ESearchCase::IgnoreCase))
		{
			const FString Value = Current.Mid(7).TrimStartAndEnd();
			if (Value.IsNumeric())
			{
				Config.InitialBots = FMath::Clamp(FCString::Atoi(*Value), 0, 24);
			}
			continue;
		}

		if (Current.Equals(TEXT("--bots"), ESearchCase::IgnoreCase) && Index + 1 < Tokens.Num())
		{
			const FString Value = Tokens[++Index].TrimStartAndEnd();
			if (Value.IsNumeric())
			{
				Config.InitialBots = FMath::Clamp(FCString::Atoi(*Value), 0, 24);
			}
			continue;
		}

		if (Current.StartsWith(TEXT("--name="), ESearchCase::IgnoreCase))
		{
			Config.PlayerName = Current.Mid(7).TrimStartAndEnd();
			continue;
		}

		if (Current.Equals(TEXT("--name"), ESearchCase::IgnoreCase) && Index + 1 < Tokens.Num())
		{
			Config.PlayerName = Tokens[++Index].TrimStartAndEnd();
			continue;
		}
	}

	return Config;
}
