#pragma once

#include "CoreMinimal.h"
#include "Widgets/SCompoundWidget.h"

class SEditableTextBox;
class STextBlock;

DECLARE_DELEGATE_ThreeParams(FMobaConnectDelegate, const FString& /*ServerAddress*/, const FString& /*PlayerName*/, int32 /*BotCount*/);
DECLARE_DELEGATE(FMobaSimpleDelegate);

class SMobaArenaMenu : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SMobaArenaMenu)
		: _InitialServerAddress(TEXT("127.0.0.1:7777"))
		, _InitialPlayerName(TEXT("Archmage"))
		, _InitialBotCount(5)
		, _bIsConnected(false)
	{}
		SLATE_ARGUMENT(FString, InitialServerAddress)
		SLATE_ARGUMENT(FString, InitialPlayerName)
		SLATE_ARGUMENT(int32, InitialBotCount)
		SLATE_ARGUMENT(bool, bIsConnected)
		SLATE_EVENT(FMobaConnectDelegate, OnConnect)
		SLATE_EVENT(FMobaSimpleDelegate, OnResume)
		SLATE_EVENT(FMobaSimpleDelegate, OnDisconnect)
		SLATE_EVENT(FMobaSimpleDelegate, OnQuit)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);
	void SetStatusText(const FString& InStatus, bool bIsError = false);
	void SetConnectedState(bool bInConnected);

private:
	FReply HandleConnectClicked();
	FReply HandleResumeClicked();
	FReply HandleDisconnectClicked();
	FReply HandleQuitClicked();

	TSharedPtr<SEditableTextBox> ServerInput;
	TSharedPtr<SEditableTextBox> NameInput;
	TSharedPtr<SEditableTextBox> BotsInput;
	TSharedPtr<STextBlock> StatusLabel;

	FMobaConnectDelegate OnConnectDelegate;
	FMobaSimpleDelegate OnResumeDelegate;
	FMobaSimpleDelegate OnDisconnectDelegate;
	FMobaSimpleDelegate OnQuitDelegate;

	bool bIsConnected = false;
};
