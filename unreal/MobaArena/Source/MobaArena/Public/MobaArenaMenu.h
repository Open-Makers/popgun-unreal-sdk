#pragma once

#include "CoreMinimal.h"
#include "Styling/SlateBrush.h"
#include "Styling/SlateTypes.h"
#include "UObject/GCObject.h"
#include "Widgets/SCompoundWidget.h"

class SEditableTextBox;
class UTexture2D;

DECLARE_DELEGATE_ThreeParams(FMobaConnectDelegate, const FString& /*ServerAddress*/, const FString& /*PlayerName*/, int32 /*BotCount*/);
DECLARE_DELEGATE(FMobaSimpleDelegate);

class SMobaArenaMenu : public SCompoundWidget, public FGCObject
{
public:
	SLATE_BEGIN_ARGS(SMobaArenaMenu)
		: _InitialServerAddress(TEXT(""))
		, _InitialPlayerName(TEXT("Archmage"))
		, _InitialBotCount(5)
		, _IsConnected(false)
		, _IsConnecting(false)
		, _StatusText(TEXT("Ready to connect"))
		, _ErrorTitle(TEXT(""))
		, _ErrorDetail(TEXT(""))
	{}
		SLATE_ARGUMENT(FString, InitialServerAddress)
		SLATE_ARGUMENT(FString, InitialPlayerName)
		SLATE_ARGUMENT(int32, InitialBotCount)
		SLATE_ATTRIBUTE(bool, IsConnected)
		SLATE_ATTRIBUTE(bool, IsConnecting)
		SLATE_ATTRIBUTE(FString, StatusText)
		SLATE_ATTRIBUTE(FString, ErrorTitle)
		SLATE_ATTRIBUTE(FString, ErrorDetail)
		SLATE_EVENT(FMobaConnectDelegate, OnConnect)
		SLATE_EVENT(FMobaSimpleDelegate, OnCancelConnect)
		SLATE_EVENT(FMobaSimpleDelegate, OnEscape)
		SLATE_EVENT(FMobaSimpleDelegate, OnResume)
		SLATE_EVENT(FMobaSimpleDelegate, OnDisconnect)
		SLATE_EVENT(FMobaSimpleDelegate, OnQuit)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);

	virtual bool SupportsKeyboardFocus() const override { return true; }
	virtual FReply OnPreviewKeyDown(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent) override;
	virtual FReply OnKeyDown(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent) override;

	virtual void AddReferencedObjects(FReferenceCollector& Collector) override;
	virtual FString GetReferencerName() const override { return TEXT("SMobaArenaMenu"); }

private:
	void InitVisualAssetsAndStyles();

	FReply HandleConnectClicked();
	FReply HandleCancelConnectClicked();
	FReply HandleResumeClicked();
	FReply HandleDisconnectClicked();
	FReply HandleQuitClicked();
	FReply HandleBotPresetClicked(int32 BotCount);
	void HandleBotsTextChanged(const FText& NewText);
	void HandleInputCommitted(const FText& NewText, ETextCommit::Type CommitType);

	TSharedRef<SWidget> BuildHeader();
	TSharedRef<SWidget> BuildLeftArenaColumn();
	TSharedRef<SWidget> BuildRightSetupColumn();
	TSharedRef<SWidget> BuildFooterBar();
	TSharedRef<SWidget> BuildBotPresetCard(const FString& Title, const FString& Subtitle, int32 BotCount);
	TSharedRef<SWidget> BuildKeycapHint(const FString& KeyText, const FString& LabelText);

	TAttribute<bool> IsConnectedAttr;
	TAttribute<bool> IsConnectingAttr;
	TAttribute<FString> StatusTextAttr;
	TAttribute<FString> ErrorTitleAttr;
	TAttribute<FString> ErrorDetailAttr;

	FMobaConnectDelegate OnConnectDelegate;
	FMobaSimpleDelegate OnCancelConnectDelegate;
	FMobaSimpleDelegate OnEscapeDelegate;
	FMobaSimpleDelegate OnResumeDelegate;
	FMobaSimpleDelegate OnDisconnectDelegate;
	FMobaSimpleDelegate OnQuitDelegate;

	TSharedPtr<SEditableTextBox> ServerInput;
	TSharedPtr<SEditableTextBox> NameInput;
	TSharedPtr<SEditableTextBox> BotsInput;

	TObjectPtr<UTexture2D> CrestTexture = nullptr;
	TObjectPtr<UTexture2D> TacticalMapTexture = nullptr;
	TObjectPtr<UTexture2D> ButtonGradientTexture = nullptr;
	TObjectPtr<UTexture2D> AzureBadgeTexture = nullptr;
	TObjectPtr<UTexture2D> CrimsonBadgeTexture = nullptr;

	FSlateBrush CrestBrush;
	FSlateBrush TacticalMapBrush;
	FSlateBrush AzureBadgeBrush;
	FSlateBrush CrimsonBadgeBrush;

	FEditableTextBoxStyle InputBoxStyle;
	FEditableTextBoxStyle CompactInputBoxStyle;

	FButtonStyle PrimaryGoldButtonStyle;
	FButtonStyle DangerButtonStyle;
	FButtonStyle ExitButtonStyle;
	FButtonStyle PresetButtonStyle;

	int32 SelectedBotCount = 5;
};
