#pragma once

#include "CoreMinimal.h"
#include "Widgets/SCompoundWidget.h"

class ASpaceArenaPawn;
class SEditableTextBox;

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

private:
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

	TSharedRef<SWidget> MakeSectionHeader(const FString& Title, const FLinearColor& Color) const;
	TSharedRef<SWidget> MakeChoiceButton(const FString& Label, TFunction<bool()> IsSelected, FOnClicked OnClicked) const;

	TWeakObjectPtr<ASpaceArenaPawn> OwnerPawn;
	TSharedPtr<SEditableTextBox> PlayerNameBox;
	TSharedPtr<SEditableTextBox> ServerAddressBox;
	float PendingBotSliderValue = 4.0f;
	float PendingSensitivityValue = 1.0f;
};
