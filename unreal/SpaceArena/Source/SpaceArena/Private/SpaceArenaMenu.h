#pragma once

#include "CoreMinimal.h"
#include "Widgets/SCompoundWidget.h"

class ASpaceArenaPawn;
class SEditableTextBox;
class SScrollBox;

enum class ESpaceArenaMenuTab : uint8
{
	Session = 0,
	Controls,
	Display,
	Audio,
	Bots,
	Keybinds,
};

class SSpaceArenaMenu : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SSpaceArenaMenu) {}
		SLATE_ARGUMENT(TWeakObjectPtr<ASpaceArenaPawn>, OwnerPawn)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);

	virtual bool SupportsKeyboardFocus() const override { return true; }
	virtual FReply OnKeyDown(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent) override;

	void SyncFromPawn();

	ESpaceArenaMenuTab GetActiveTab() const { return ActiveTab; }
	int32 GetBuiltKeybindRowCount() const { return BuiltKeybindRowCount; }

private:
	FReply SelectTab(ESpaceArenaMenuTab Tab);
	FReply HandleConnectOrDisconnect();
	FReply HandleResume();
	FReply HandleQuit();
	FReply SelectShipClass(int32 ClassIndex);
	FReply SelectBotDifficulty(int32 DifficultyIndex);
	FReply SelectWindowMode(int32 ModeIndex);
	FReply SelectResolution(int32 Width, int32 Height);
	FReply HandlePrevTrack();
	FReply HandleNextTrack();
	FReply HandleToggleMusicMute();

	TSharedRef<SWidget> BuildHeader() const;
	TSharedRef<SWidget> BuildTabBar();
	TSharedRef<SWidget> BuildTabButton(ESpaceArenaMenuTab Tab, const FString& Label, const TCHAR* KeyHint = nullptr);
	TSharedRef<SWidget> BuildFooter();

	TSharedRef<SWidget> BuildSessionTab();
	TSharedRef<SWidget> BuildControlsTab();
	TSharedRef<SWidget> BuildDisplayTab();
	TSharedRef<SWidget> BuildAudioTab();
	TSharedRef<SWidget> BuildBotsTab();
	TSharedRef<SWidget> BuildKeybindsTab();

	TSharedRef<SWidget> MakeSectionHeader(const FString& Title, const FLinearColor& Color) const;
	TSharedRef<SWidget> MakeChoiceButton(const FString& Label, TFunction<bool()> IsSelected, FOnClicked OnClicked) const;
	TSharedRef<SWidget> MakeShipClassCard(int32 ClassIndex, const FString& Label);
	TSharedRef<SWidget> MakeLabeledRow(const FString& Label, TSharedRef<SWidget> Content) const;

	TWeakObjectPtr<ASpaceArenaPawn> OwnerPawn;
	TSharedPtr<SEditableTextBox> PlayerNameBox;
	TSharedPtr<SEditableTextBox> ServerAddressBox;
	TSharedPtr<SScrollBox> TabScrollBox;
	ESpaceArenaMenuTab ActiveTab = ESpaceArenaMenuTab::Session;
	int32 BuiltKeybindRowCount = 0;
	float PendingBotSliderValue = 4.0f;
	float PendingSensitivityValue = 1.0f;
};
