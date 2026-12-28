#include "SpaceArenaMenu.h"
#include "Engine/World.h"
#include "GameFramework/GameUserSettings.h"
#include "GenericPlatform/GenericPlatformMisc.h"
#include "PopgunClientComponent.h"
#include "PopgunTypes.h"
#include "SpaceArenaAudio.h"
#include "SpaceArenaPawn.h"
#include "Styling/CoreStyle.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Widgets/Input/SSlider.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/Layout/SSeparator.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SOverlay.h"
#include "Widgets/Text/STextBlock.h"

namespace
{
	const FLinearColor AccentCyan(0.18f, 0.90f, 1.0f, 1.0f);
	const FLinearColor AccentPink(1.0f, 0.35f, 0.75f, 1.0f);
	const FLinearColor LabelTint(0.76f, 0.85f, 0.96f, 1.0f);
	const FLinearColor CardBg(0.032f, 0.048f, 0.105f, 0.96f);
	const FLinearColor DimOverlayBg(0.01f, 0.02f, 0.05f, 0.14f);
	const FLinearColor ActiveBtnTint(0.16f, 0.72f, 0.88f, 1.0f);
	const FLinearColor IdleBtnTint(0.14f, 0.19f, 0.29f, 1.0f);
}

void SSpaceArenaMenu::Construct(const FArguments& InArgs)
{
	OwnerPawn = InArgs._OwnerPawn;
	if (ASpaceArenaPawn* Pawn = OwnerPawn.Get())
	{
		PendingBotSliderValue = static_cast<float>(Pawn->GetDesiredBotCount());
		PendingSensitivityValue = Pawn->GetMouseSensitivity();
	}

	const FSlateBrush* WhiteBrush = FCoreStyle::Get().GetBrush(TEXT("GenericWhiteBox"));

	ChildSlot
	[
		SNew(SBorder)
		.BorderImage(WhiteBrush)
		.BorderBackgroundColor(DimOverlayBg)
		.HAlign(HAlign_Left)
		.VAlign(VAlign_Center)
		.Padding(FMargin(44.0f, 24.0f, 0.0f, 24.0f))
		[
			// Outer cyan frame
			SNew(SBorder)
			.BorderImage(WhiteBrush)
			.BorderBackgroundColor(FLinearColor(0.20f, 0.88f, 1.0f, 0.88f))
			.Padding(FMargin(2.0f))
			[
				SNew(SBorder)
				.BorderImage(WhiteBrush)
				.BorderBackgroundColor(CardBg)
				.Padding(FMargin(18.0f, 16.0f))
				[
					SNew(SBox)
					.WidthOverride(420.0f)
					.MaxDesiredHeight(640.0f)
					[
						SNew(SVerticalBox)

						// Title
						+ SVerticalBox::Slot()
						.AutoHeight()
						.Padding(0.0f, 0.0f, 0.0f, 8.0f)
						[
							SNew(STextBlock)
							.Text(FText::FromString(TEXT("POPGUN SPACE ARENA")))
							.Justification(ETextJustify::Center)
							.ColorAndOpacity(AccentCyan)
							.Font(FCoreStyle::GetDefaultFontStyle("Bold", 18))
						]

						// Live status line
						+ SVerticalBox::Slot()
						.AutoHeight()
						.Padding(0.0f, 0.0f, 0.0f, 10.0f)
						[
							SNew(STextBlock)
							.Justification(ETextJustify::Center)
							.Font(FCoreStyle::GetDefaultFontStyle("Regular", 10))
							.ColorAndOpacity_Lambda([WeakPawn = OwnerPawn]()
							{
								if (const ASpaceArenaPawn* Pawn = WeakPawn.Get())
								{
									if (const UPopgunClientComponent* Client = Pawn->GetPopgunClient())
									{
										if (Client->IsConnected())
										{
											return FSlateColor(FLinearColor(0.32f, 0.96f, 0.76f, 1.0f));
										}
										if (Client->IsConnecting())
										{
											return FSlateColor(FLinearColor(1.0f, 0.82f, 0.30f, 1.0f));
										}
									}
								}
								return FSlateColor(FLinearColor(0.75f, 0.82f, 0.92f, 1.0f));
							})
							.Text_Lambda([WeakPawn = OwnerPawn]()
							{
								if (const ASpaceArenaPawn* Pawn = WeakPawn.Get())
								{
									if (const UPopgunClientComponent* Client = Pawn->GetPopgunClient())
									{
										return FText::FromString(FString::Printf(
											TEXT("Status: %s  |  Server: %s"),
											*Client->GetStatusText(),
											*Pawn->GetServerAddress()
										));
									}
								}
								return FText::FromString(TEXT("Status: disconnected"));
							})
						]

						// Scrollable settings body
						+ SVerticalBox::Slot()
						.FillHeight(1.0f)
						[
							SNew(SScrollBox)

							// Pilot Name
							+ SScrollBox::Slot()
							.Padding(0.0f, 4.0f)
							[
								SNew(SHorizontalBox)
								+ SHorizontalBox::Slot()
								.AutoWidth()
								.VAlign(VAlign_Center)
								[
									SNew(SBox)
									.WidthOverride(108.0f)
									[
										SNew(STextBlock)
										.Text(FText::FromString(TEXT("Pilot Name")))
										.ColorAndOpacity(LabelTint)
									]
								]
								+ SHorizontalBox::Slot()
								.FillWidth(1.0f)
								[
									SAssignNew(PlayerNameBox, SEditableTextBox)
									.HintText(FText::FromString(TEXT("e.g. Maverick")))
									.OnTextChanged_Lambda([WeakPawn = OwnerPawn](const FText& NewText)
									{
										if (ASpaceArenaPawn* Pawn = WeakPawn.Get())
										{
											FString Trimmed = NewText.ToString().Left(24);
											Pawn->SetPilotName(Trimmed);
										}
									})
									.OnTextCommitted_Lambda([this](const FText&, ETextCommit::Type CommitType)
									{
										if (CommitType == ETextCommit::OnEnter)
										{
											HandleConnectOrDisconnect();
										}
									})
								]
							]

							// Ship Class (local hull)
							+ SScrollBox::Slot()
							.Padding(0.0f, 4.0f)
							[
								SNew(SHorizontalBox)
								+ SHorizontalBox::Slot()
								.AutoWidth()
								.VAlign(VAlign_Center)
								[
									SNew(SBox)
									.WidthOverride(108.0f)
									[
										SNew(STextBlock)
										.Text(FText::FromString(TEXT("Ship Class")))
										.ColorAndOpacity(LabelTint)
									]
								]
								+ SHorizontalBox::Slot()
								.FillWidth(1.0f)
								[
									SNew(SHorizontalBox)
									+ SHorizontalBox::Slot().FillWidth(1.0f).Padding(0.0f, 0.0f, 4.0f, 0.0f)
									[
										MakeChoiceButton(TEXT("Viper"), [WeakPawn = OwnerPawn]() {
											const ASpaceArenaPawn* P = WeakPawn.Get();
											return P && P->GetShipClass() == 0;
										}, FOnClicked::CreateSP(this, &SSpaceArenaMenu::SelectShipClass, 0))
									]
									+ SHorizontalBox::Slot().FillWidth(1.0f).Padding(0.0f, 0.0f, 4.0f, 0.0f)
									[
										MakeChoiceButton(TEXT("Nova"), [WeakPawn = OwnerPawn]() {
											const ASpaceArenaPawn* P = WeakPawn.Get();
											return P && P->GetShipClass() == 1;
										}, FOnClicked::CreateSP(this, &SSpaceArenaMenu::SelectShipClass, 1))
									]
									+ SHorizontalBox::Slot().FillWidth(1.0f).Padding(0.0f, 0.0f, 4.0f, 0.0f)
									[
										MakeChoiceButton(TEXT("Wraith"), [WeakPawn = OwnerPawn]() {
											const ASpaceArenaPawn* P = WeakPawn.Get();
											return P && P->GetShipClass() == 2;
										}, FOnClicked::CreateSP(this, &SSpaceArenaMenu::SelectShipClass, 2))
									]
									+ SHorizontalBox::Slot().FillWidth(1.0f)
									[
										MakeChoiceButton(TEXT("Bastion"), [WeakPawn = OwnerPawn]() {
											const ASpaceArenaPawn* P = WeakPawn.Get();
											return P && P->GetShipClass() == 3;
										}, FOnClicked::CreateSP(this, &SSpaceArenaMenu::SelectShipClass, 3))
									]
								]
							]

							// Server Address + Connect/Disconnect
							+ SScrollBox::Slot()
							.Padding(0.0f, 8.0f, 0.0f, 2.0f)
							[
								SNew(STextBlock)
								.Text(FText::FromString(TEXT("Server Address (Host:Port or IP:Port)")))
								.ColorAndOpacity(LabelTint)
							]
							+ SScrollBox::Slot()
							.Padding(0.0f, 2.0f, 0.0f, 8.0f)
							[
								SNew(SHorizontalBox)
								+ SHorizontalBox::Slot()
								.FillWidth(1.0f)
								.Padding(0.0f, 0.0f, 8.0f, 0.0f)
								[
									SAssignNew(ServerAddressBox, SEditableTextBox)
									.HintText(FText::FromString(TEXT("127.0.0.1:7777")))
									.OnTextCommitted_Lambda([this](const FText&, ETextCommit::Type CommitType)
									{
										if (CommitType == ETextCommit::OnEnter)
										{
											HandleConnectOrDisconnect();
										}
									})
								]
								+ SHorizontalBox::Slot()
								.AutoWidth()
								[
									SNew(SBox)
									.MinDesiredWidth(116.0f)
									[
										SNew(SButton)
										.ButtonColorAndOpacity_Lambda([WeakPawn = OwnerPawn]()
										{
											const ASpaceArenaPawn* P = WeakPawn.Get();
											const UPopgunClientComponent* C = P ? P->GetPopgunClient() : nullptr;
											if (C && (C->IsConnected() || C->IsConnecting()))
											{
												return FSlateColor(FLinearColor(0.85f, 0.25f, 0.30f, 1.0f));
											}
											return FSlateColor(ActiveBtnTint);
										})
										.HAlign(HAlign_Center)
										.VAlign(VAlign_Center)
										.OnClicked(this, &SSpaceArenaMenu::HandleConnectOrDisconnect)
										[
											SNew(STextBlock)
											.Font(FCoreStyle::GetDefaultFontStyle("Bold", 10))
											.ColorAndOpacity(FLinearColor::White)
											.Text_Lambda([WeakPawn = OwnerPawn]()
											{
												const ASpaceArenaPawn* P = WeakPawn.Get();
												const UPopgunClientComponent* C = P ? P->GetPopgunClient() : nullptr;
												if (C && (C->IsConnected() || C->IsConnecting()))
												{
													return FText::FromString(TEXT("Disconnect"));
												}
												return FText::FromString(TEXT("Connect"));
											})
										]
									]
								]
							]

							+ SScrollBox::Slot().Padding(0.0f, 6.0f) [ SNew(SSeparator) ]

							// CONTROLS section
							+ SScrollBox::Slot()
							.Padding(0.0f, 2.0f, 0.0f, 4.0f)
							[
								MakeSectionHeader(TEXT("CONTROLS"), AccentCyan)
							]
							+ SScrollBox::Slot()
							.Padding(0.0f, 4.0f)
							[
								SNew(SHorizontalBox)
								+ SHorizontalBox::Slot()
								.AutoWidth()
								.VAlign(VAlign_Center)
								[
									SNew(SBox)
									.WidthOverride(108.0f)
									[
										SNew(STextBlock)
										.Text(FText::FromString(TEXT("Sensitivity")))
										.ColorAndOpacity(LabelTint)
									]
								]
								+ SHorizontalBox::Slot()
								.FillWidth(1.0f)
								.VAlign(VAlign_Center)
								.Padding(0.0f, 0.0f, 10.0f, 0.0f)
								[
									SNew(SSlider)
									.MinValue(ASpaceArenaPawn::MinMouseSensitivity)
									.MaxValue(ASpaceArenaPawn::MaxMouseSensitivity)
									.StepSize(0.05f)
									.Value_Lambda([this]() { return PendingSensitivityValue; })
									.OnValueChanged_Lambda([this](float NewVal)
									{
										const float Snapped = FMath::Clamp(
											FMath::RoundToFloat(NewVal * 20.0f) / 20.0f,
											ASpaceArenaPawn::MinMouseSensitivity,
											ASpaceArenaPawn::MaxMouseSensitivity
										);
										PendingSensitivityValue = Snapped;
										if (ASpaceArenaPawn* P = OwnerPawn.Get())
										{
											P->SetMouseSensitivity(Snapped, false);
										}
									})
									.OnMouseCaptureEnd_Lambda([this]()
									{
										if (ASpaceArenaPawn* P = OwnerPawn.Get())
										{
											P->SetMouseSensitivity(PendingSensitivityValue, true);
										}
									})
								]
								+ SHorizontalBox::Slot()
								.AutoWidth()
								.VAlign(VAlign_Center)
								[
									SNew(SBox)
									.WidthOverride(44.0f)
									[
										SNew(STextBlock)
										.Justification(ETextJustify::Right)
										.ColorAndOpacity(FLinearColor::White)
										.Text_Lambda([this]()
										{
											return FText::FromString(FString::Printf(TEXT("%.2fx"), PendingSensitivityValue));
										})
									]
								]
							]
							+ SScrollBox::Slot()
							.Padding(0.0f, 4.0f)
							[
								SNew(SHorizontalBox)
								+ SHorizontalBox::Slot()
								.AutoWidth()
								.VAlign(VAlign_Center)
								[
									SNew(SBox)
									.WidthOverride(108.0f)
									[
										SNew(STextBlock)
										.Text(FText::FromString(TEXT("Mouse Y-Axis")))
										.ColorAndOpacity(LabelTint)
									]
								]
								+ SHorizontalBox::Slot()
								.FillWidth(1.0f)
								[
									SNew(SHorizontalBox)
									+ SHorizontalBox::Slot().FillWidth(1.0f).Padding(0.0f, 0.0f, 4.0f, 0.0f)
									[
										MakeChoiceButton(TEXT("Normal"), [WeakPawn = OwnerPawn]() {
											const ASpaceArenaPawn* P = WeakPawn.Get();
											return P && !P->IsMouseYInverted();
										}, FOnClicked::CreateLambda([WeakPawn = OwnerPawn]() {
											if (ASpaceArenaPawn* P = WeakPawn.Get())
											{
												P->SetInvertMouseY(false, true);
											}
											return FReply::Handled();
										}))
									]
									+ SHorizontalBox::Slot().FillWidth(1.0f)
									[
										MakeChoiceButton(TEXT("Inverted (I)"), [WeakPawn = OwnerPawn]() {
											const ASpaceArenaPawn* P = WeakPawn.Get();
											return P && P->IsMouseYInverted();
										}, FOnClicked::CreateLambda([WeakPawn = OwnerPawn]() {
											if (ASpaceArenaPawn* P = WeakPawn.Get())
											{
												P->SetInvertMouseY(true, true);
											}
											return FReply::Handled();
										}))
									]
								]
							]
							+ SScrollBox::Slot()
							.Padding(0.0f, 4.0f)
							[
								SNew(SHorizontalBox)
								+ SHorizontalBox::Slot()
								.AutoWidth()
								.VAlign(VAlign_Center)
								[
									SNew(SBox)
									.WidthOverride(108.0f)
									[
										SNew(STextBlock)
										.Text(FText::FromString(TEXT("Mouse X-Axis")))
										.ColorAndOpacity(LabelTint)
									]
								]
								+ SHorizontalBox::Slot()
								.FillWidth(1.0f)
								[
									SNew(SHorizontalBox)
									+ SHorizontalBox::Slot().FillWidth(1.0f).Padding(0.0f, 0.0f, 4.0f, 0.0f)
									[
										MakeChoiceButton(TEXT("Normal"), [WeakPawn = OwnerPawn]() {
											const ASpaceArenaPawn* P = WeakPawn.Get();
											return P && !P->IsMouseXInverted();
										}, FOnClicked::CreateLambda([WeakPawn = OwnerPawn]() {
											if (ASpaceArenaPawn* P = WeakPawn.Get())
											{
												P->SetInvertMouseX(false, true);
											}
											return FReply::Handled();
										}))
									]
									+ SHorizontalBox::Slot().FillWidth(1.0f)
									[
										MakeChoiceButton(TEXT("Inverted"), [WeakPawn = OwnerPawn]() {
											const ASpaceArenaPawn* P = WeakPawn.Get();
											return P && P->IsMouseXInverted();
										}, FOnClicked::CreateLambda([WeakPawn = OwnerPawn]() {
											if (ASpaceArenaPawn* P = WeakPawn.Get())
											{
												P->SetInvertMouseX(true, true);
											}
											return FReply::Handled();
										}))
									]
								]
							]

							+ SScrollBox::Slot().Padding(0.0f, 6.0f) [ SNew(SSeparator) ]

							// BOTS section
							+ SScrollBox::Slot()
							.Padding(0.0f, 2.0f, 0.0f, 4.0f)
							[
								MakeSectionHeader(TEXT("BOTS (STRESS TEST)"), AccentPink)
							]
							+ SScrollBox::Slot()
							.Padding(0.0f, 2.0f)
							[
								SNew(SCheckBox)
								.IsChecked_Lambda([WeakPawn = OwnerPawn]()
								{
									const ASpaceArenaPawn* P = WeakPawn.Get();
									return (P && P->AreBotsEnabled()) ? ECheckBoxState::Checked : ECheckBoxState::Unchecked;
								})
								.OnCheckStateChanged_Lambda([WeakPawn = OwnerPawn](ECheckBoxState NewState)
								{
									if (ASpaceArenaPawn* P = WeakPawn.Get())
									{
										P->SetBotsEnabled(NewState == ECheckBoxState::Checked);
									}
								})
								[
									SNew(STextBlock)
									.Text(FText::FromString(TEXT("Enable AI Bots")))
									.ColorAndOpacity(FLinearColor::White)
								]
							]
							+ SScrollBox::Slot()
							.Padding(0.0f, 4.0f)
							[
								SNew(SHorizontalBox)
								+ SHorizontalBox::Slot()
								.AutoWidth()
								.VAlign(VAlign_Center)
								[
									SNew(SBox)
									.WidthOverride(108.0f)
									[
										SNew(STextBlock)
										.Text(FText::FromString(TEXT("Bot Count")))
										.ColorAndOpacity(LabelTint)
									]
								]
								+ SHorizontalBox::Slot()
								.FillWidth(1.0f)
								.VAlign(VAlign_Center)
								.Padding(0.0f, 0.0f, 10.0f, 0.0f)
								[
									SNew(SSlider)
									.MinValue(0.0f)
									.MaxValue(24.0f)
									.StepSize(1.0f)
									.Value_Lambda([this]() { return PendingBotSliderValue; })
									.OnValueChanged_Lambda([this](float NewVal)
									{
										PendingBotSliderValue = FMath::RoundToFloat(NewVal);
									})
									.OnMouseCaptureEnd_Lambda([this]()
									{
										if (ASpaceArenaPawn* P = OwnerPawn.Get())
										{
											P->SetDesiredBotCount(FMath::RoundToInt(PendingBotSliderValue));
										}
									})
								]
								+ SHorizontalBox::Slot()
								.AutoWidth()
								.VAlign(VAlign_Center)
								[
									SNew(SBox)
									.WidthOverride(28.0f)
									[
										SNew(STextBlock)
										.Justification(ETextJustify::Right)
										.ColorAndOpacity(FLinearColor::White)
										.Text_Lambda([this]()
										{
											return FText::AsNumber(FMath::RoundToInt(PendingBotSliderValue));
										})
									]
								]
							]
							+ SScrollBox::Slot()
							.Padding(0.0f, 4.0f)
							[
								SNew(SHorizontalBox)
								+ SHorizontalBox::Slot()
								.AutoWidth()
								.VAlign(VAlign_Center)
								[
									SNew(SBox)
									.WidthOverride(108.0f)
									[
										SNew(STextBlock)
										.Text(FText::FromString(TEXT("Difficulty")))
										.ColorAndOpacity(LabelTint)
									]
								]
								+ SHorizontalBox::Slot()
								.FillWidth(1.0f)
								[
									SNew(SHorizontalBox)
									+ SHorizontalBox::Slot().FillWidth(1.0f).Padding(0.0f, 0.0f, 4.0f, 0.0f)
									[
										MakeChoiceButton(TEXT("Easy"), [WeakPawn = OwnerPawn]() {
											const ASpaceArenaPawn* P = WeakPawn.Get();
											return P && P->GetBotDifficulty() == 0;
										}, FOnClicked::CreateSP(this, &SSpaceArenaMenu::SelectBotDifficulty, 0))
									]
									+ SHorizontalBox::Slot().FillWidth(1.0f).Padding(0.0f, 0.0f, 4.0f, 0.0f)
									[
										MakeChoiceButton(TEXT("Normal"), [WeakPawn = OwnerPawn]() {
											const ASpaceArenaPawn* P = WeakPawn.Get();
											return P && P->GetBotDifficulty() == 1;
										}, FOnClicked::CreateSP(this, &SSpaceArenaMenu::SelectBotDifficulty, 1))
									]
									+ SHorizontalBox::Slot().FillWidth(1.0f)
									[
										MakeChoiceButton(TEXT("Hard"), [WeakPawn = OwnerPawn]() {
											const ASpaceArenaPawn* P = WeakPawn.Get();
											return P && P->GetBotDifficulty() == 2;
										}, FOnClicked::CreateSP(this, &SSpaceArenaMenu::SelectBotDifficulty, 2))
									]
								]
							]

							+ SScrollBox::Slot().Padding(0.0f, 6.0f) [ SNew(SSeparator) ]

							// DISPLAY section
							+ SScrollBox::Slot()
							.Padding(0.0f, 2.0f, 0.0f, 4.0f)
							[
								MakeSectionHeader(TEXT("DISPLAY"), AccentCyan)
							]
							+ SScrollBox::Slot()
							.Padding(0.0f, 4.0f)
							[
								SNew(SHorizontalBox)
								+ SHorizontalBox::Slot()
								.AutoWidth()
								.VAlign(VAlign_Center)
								[
									SNew(SBox)
									.WidthOverride(108.0f)
									[
										SNew(STextBlock)
										.Text(FText::FromString(TEXT("Window Mode")))
										.ColorAndOpacity(LabelTint)
									]
								]
								+ SHorizontalBox::Slot()
								.FillWidth(1.0f)
								[
									SNew(SHorizontalBox)
									+ SHorizontalBox::Slot().FillWidth(1.0f).Padding(0.0f, 0.0f, 4.0f, 0.0f)
									[
										MakeChoiceButton(TEXT("Windowed"), []() {
											const UGameUserSettings* S = UGameUserSettings::GetGameUserSettings();
											return S && S->GetFullscreenMode() == EWindowMode::Windowed;
										}, FOnClicked::CreateSP(this, &SSpaceArenaMenu::SelectWindowMode, 0))
									]
									+ SHorizontalBox::Slot().FillWidth(1.0f).Padding(0.0f, 0.0f, 4.0f, 0.0f)
									[
										MakeChoiceButton(TEXT("Borderless"), []() {
											const UGameUserSettings* S = UGameUserSettings::GetGameUserSettings();
											return S && S->GetFullscreenMode() == EWindowMode::WindowedFullscreen;
										}, FOnClicked::CreateSP(this, &SSpaceArenaMenu::SelectWindowMode, 1))
									]
									+ SHorizontalBox::Slot().FillWidth(1.0f)
									[
										MakeChoiceButton(TEXT("Fullscreen"), []() {
											const UGameUserSettings* S = UGameUserSettings::GetGameUserSettings();
											return S && S->GetFullscreenMode() == EWindowMode::Fullscreen;
										}, FOnClicked::CreateSP(this, &SSpaceArenaMenu::SelectWindowMode, 2))
									]
								]
							]
							+ SScrollBox::Slot()
							.Padding(0.0f, 4.0f)
							[
								SNew(SHorizontalBox)
								+ SHorizontalBox::Slot()
								.AutoWidth()
								.VAlign(VAlign_Center)
								[
									SNew(SBox)
									.WidthOverride(108.0f)
									[
										SNew(STextBlock)
										.Text(FText::FromString(TEXT("Resolution")))
										.ColorAndOpacity(LabelTint)
									]
								]
								+ SHorizontalBox::Slot()
								.FillWidth(1.0f)
								[
									SNew(SHorizontalBox)
									+ SHorizontalBox::Slot().FillWidth(1.0f).Padding(0.0f, 0.0f, 4.0f, 0.0f)
									[
										MakeChoiceButton(TEXT("720p"), []() {
											const UGameUserSettings* S = UGameUserSettings::GetGameUserSettings();
											return S && S->GetScreenResolution() == FIntPoint(1280, 720);
										}, FOnClicked::CreateSP(this, &SSpaceArenaMenu::SelectResolution, 1280, 720))
									]
									+ SHorizontalBox::Slot().FillWidth(1.0f).Padding(0.0f, 0.0f, 4.0f, 0.0f)
									[
										MakeChoiceButton(TEXT("900p"), []() {
											const UGameUserSettings* S = UGameUserSettings::GetGameUserSettings();
											return S && S->GetScreenResolution() == FIntPoint(1600, 900);
										}, FOnClicked::CreateSP(this, &SSpaceArenaMenu::SelectResolution, 1600, 900))
									]
									+ SHorizontalBox::Slot().FillWidth(1.0f).Padding(0.0f, 0.0f, 4.0f, 0.0f)
									[
										MakeChoiceButton(TEXT("1080p"), []() {
											const UGameUserSettings* S = UGameUserSettings::GetGameUserSettings();
											return S && S->GetScreenResolution() == FIntPoint(1920, 1080);
										}, FOnClicked::CreateSP(this, &SSpaceArenaMenu::SelectResolution, 1920, 1080))
									]
									+ SHorizontalBox::Slot().FillWidth(1.0f)
									[
										MakeChoiceButton(TEXT("1440p"), []() {
											const UGameUserSettings* S = UGameUserSettings::GetGameUserSettings();
											return S && S->GetScreenResolution() == FIntPoint(2560, 1440);
										}, FOnClicked::CreateSP(this, &SSpaceArenaMenu::SelectResolution, 2560, 1440))
									]
								]
							]
							+ SScrollBox::Slot()
							.Padding(0.0f, 6.0f)
							[
								SNew(SHorizontalBox)
								+ SHorizontalBox::Slot()
								.FillWidth(1.0f)
								[
									SNew(SCheckBox)
									.IsChecked_Lambda([]()
									{
										const UGameUserSettings* S = UGameUserSettings::GetGameUserSettings();
										return (S && S->IsVSyncEnabled()) ? ECheckBoxState::Checked : ECheckBoxState::Unchecked;
									})
									.OnCheckStateChanged_Lambda([](ECheckBoxState NewState)
									{
										if (UGameUserSettings* S = UGameUserSettings::GetGameUserSettings())
										{
											S->SetVSyncEnabled(NewState == ECheckBoxState::Checked);
											S->ApplySettings(false);
										}
									})
									[
										SNew(STextBlock)
										.Text(FText::FromString(TEXT("V-Sync")))
										.ColorAndOpacity(FLinearColor::White)
									]
								]
								+ SHorizontalBox::Slot()
								.FillWidth(1.0f)
								[
									SNew(SCheckBox)
									.IsChecked_Lambda([WeakPawn = OwnerPawn]()
									{
										const ASpaceArenaPawn* P = WeakPawn.Get();
										return (P && P->IsTelemetryVisible()) ? ECheckBoxState::Checked : ECheckBoxState::Unchecked;
									})
									.OnCheckStateChanged_Lambda([WeakPawn = OwnerPawn](ECheckBoxState NewState)
									{
										if (ASpaceArenaPawn* P = WeakPawn.Get())
										{
											P->SetTelemetryVisible(NewState == ECheckBoxState::Checked);
										}
									})
									[
										SNew(STextBlock)
										.Text(FText::FromString(TEXT("Telemetry (F3)")))
										.ColorAndOpacity(FLinearColor::White)
									]
								]
							]

							+ SScrollBox::Slot().Padding(0.0f, 6.0f) [ SNew(SSeparator) ]

							// AUDIO section
							+ SScrollBox::Slot()
							.Padding(0.0f, 2.0f, 0.0f, 4.0f)
							[
								MakeSectionHeader(TEXT("AUDIO"), AccentCyan)
							]
							+ SScrollBox::Slot()
							.Padding(0.0f, 4.0f)
							[
								SNew(SHorizontalBox)
								+ SHorizontalBox::Slot()
								.AutoWidth()
								.VAlign(VAlign_Center)
								[
									SNew(SBox)
									.WidthOverride(108.0f)
									[
										SNew(STextBlock)
										.Text(FText::FromString(TEXT("Soundtrack")))
										.ColorAndOpacity(LabelTint)
									]
								]
								+ SHorizontalBox::Slot()
								.AutoWidth()
								.Padding(0.0f, 0.0f, 4.0f, 0.0f)
								[
									SNew(SButton)
									.ButtonColorAndOpacity(IdleBtnTint)
									.OnClicked(this, &SSpaceArenaMenu::HandlePrevTrack)
									[
										SNew(STextBlock)
										.Text(FText::FromString(TEXT(" < ")))
										.ColorAndOpacity(FLinearColor::White)
									]
								]
								+ SHorizontalBox::Slot()
								.FillWidth(1.0f)
								.VAlign(VAlign_Center)
								.Padding(4.0f, 0.0f)
								[
									SNew(STextBlock)
									.Justification(ETextJustify::Center)
									.ColorAndOpacity(FLinearColor::White)
									.Text_Lambda([WeakPawn = OwnerPawn]()
									{
										const ASpaceArenaPawn* P = WeakPawn.Get();
										const USpaceArenaAudioSubsystem* Audio = P ? USpaceArenaAudioSubsystem::Get(P->GetWorld()) : nullptr;
										if (!Audio)
										{
											return FText::FromString(TEXT("Synthaurion"));
										}
										return FText::FromString(Audio->GetTrackTitle(Audio->GetCurrentTrackIndex()));
									})
								]
								+ SHorizontalBox::Slot()
								.AutoWidth()
								.Padding(4.0f, 0.0f, 6.0f, 0.0f)
								[
									SNew(SButton)
									.ButtonColorAndOpacity(IdleBtnTint)
									.OnClicked(this, &SSpaceArenaMenu::HandleNextTrack)
									[
										SNew(STextBlock)
										.Text(FText::FromString(TEXT(" > ")))
										.ColorAndOpacity(FLinearColor::White)
									]
								]
								+ SHorizontalBox::Slot()
								.AutoWidth()
								[
									SNew(SButton)
									.ButtonColorAndOpacity_Lambda([WeakPawn = OwnerPawn]()
									{
										const ASpaceArenaPawn* P = WeakPawn.Get();
										const USpaceArenaAudioSubsystem* Audio = P ? USpaceArenaAudioSubsystem::Get(P->GetWorld()) : nullptr;
										return (Audio && !Audio->IsMusicMuted()) ? FSlateColor(ActiveBtnTint) : FSlateColor(IdleBtnTint);
									})
									.OnClicked(this, &SSpaceArenaMenu::HandleToggleMusicMute)
									[
										SNew(STextBlock)
										.ColorAndOpacity(FLinearColor::White)
										.Text_Lambda([WeakPawn = OwnerPawn]()
										{
											const ASpaceArenaPawn* P = WeakPawn.Get();
											const USpaceArenaAudioSubsystem* Audio = P ? USpaceArenaAudioSubsystem::Get(P->GetWorld()) : nullptr;
											return (Audio && Audio->IsMusicMuted())
												? FText::FromString(TEXT("MUTED"))
												: FText::FromString(TEXT("MUSIC ON"));
										})
									]
								]
							]
							+ SScrollBox::Slot()
							.Padding(0.0f, 3.0f)
							[
								SNew(SHorizontalBox)
								+ SHorizontalBox::Slot()
								.AutoWidth()
								.VAlign(VAlign_Center)
								[
									SNew(SBox)
									.WidthOverride(108.0f)
									[
										SNew(STextBlock)
										.Text(FText::FromString(TEXT("Music Volume")))
										.ColorAndOpacity(LabelTint)
									]
								]
								+ SHorizontalBox::Slot()
								.FillWidth(1.0f)
								.VAlign(VAlign_Center)
								.Padding(0.0f, 0.0f, 10.0f, 0.0f)
								[
									SNew(SSlider)
									.MinValue(0.0f)
									.MaxValue(1.0f)
									.StepSize(0.05f)
									.Value_Lambda([WeakPawn = OwnerPawn]()
									{
										const ASpaceArenaPawn* P = WeakPawn.Get();
										const USpaceArenaAudioSubsystem* Audio = P ? USpaceArenaAudioSubsystem::Get(P->GetWorld()) : nullptr;
										return Audio ? Audio->GetMusicVolume() : 0.7f;
									})
									.OnValueChanged_Lambda([WeakPawn = OwnerPawn](float NewVal)
									{
										if (const ASpaceArenaPawn* P = WeakPawn.Get())
										{
											if (USpaceArenaAudioSubsystem* Audio = USpaceArenaAudioSubsystem::Get(P->GetWorld()))
											{
												Audio->SetMusicVolume(NewVal);
											}
										}
									})
								]
								+ SHorizontalBox::Slot()
								.AutoWidth()
								.VAlign(VAlign_Center)
								[
									SNew(SBox)
									.WidthOverride(38.0f)
									[
										SNew(STextBlock)
										.Justification(ETextJustify::Right)
										.ColorAndOpacity(FLinearColor::White)
										.Text_Lambda([WeakPawn = OwnerPawn]()
										{
											const ASpaceArenaPawn* P = WeakPawn.Get();
											const USpaceArenaAudioSubsystem* Audio = P ? USpaceArenaAudioSubsystem::Get(P->GetWorld()) : nullptr;
											const int32 Pct = FMath::RoundToInt((Audio ? Audio->GetMusicVolume() : 0.7f) * 100.0f);
											return FText::FromString(FString::Printf(TEXT("%d%%"), Pct));
										})
									]
								]
							]
							+ SScrollBox::Slot()
							.Padding(0.0f, 3.0f)
							[
								SNew(SHorizontalBox)
								+ SHorizontalBox::Slot()
								.AutoWidth()
								.VAlign(VAlign_Center)
								[
									SNew(SBox)
									.WidthOverride(108.0f)
									[
										SNew(STextBlock)
										.Text(FText::FromString(TEXT("SFX Volume")))
										.ColorAndOpacity(LabelTint)
									]
								]
								+ SHorizontalBox::Slot()
								.FillWidth(1.0f)
								.VAlign(VAlign_Center)
								.Padding(0.0f, 0.0f, 10.0f, 0.0f)
								[
									SNew(SSlider)
									.MinValue(0.0f)
									.MaxValue(1.0f)
									.StepSize(0.05f)
									.Value_Lambda([WeakPawn = OwnerPawn]()
									{
										const ASpaceArenaPawn* P = WeakPawn.Get();
										const USpaceArenaAudioSubsystem* Audio = P ? USpaceArenaAudioSubsystem::Get(P->GetWorld()) : nullptr;
										return Audio ? Audio->GetSfxVolume() : 0.85f;
									})
									.OnValueChanged_Lambda([WeakPawn = OwnerPawn](float NewVal)
									{
										if (const ASpaceArenaPawn* P = WeakPawn.Get())
										{
											if (USpaceArenaAudioSubsystem* Audio = USpaceArenaAudioSubsystem::Get(P->GetWorld()))
											{
												Audio->SetSfxVolume(NewVal);
											}
										}
									})
								]
								+ SHorizontalBox::Slot()
								.AutoWidth()
								.VAlign(VAlign_Center)
								[
									SNew(SBox)
									.WidthOverride(38.0f)
									[
										SNew(STextBlock)
										.Justification(ETextJustify::Right)
										.ColorAndOpacity(FLinearColor::White)
										.Text_Lambda([WeakPawn = OwnerPawn]()
										{
											const ASpaceArenaPawn* P = WeakPawn.Get();
											const USpaceArenaAudioSubsystem* Audio = P ? USpaceArenaAudioSubsystem::Get(P->GetWorld()) : nullptr;
											const int32 Pct = FMath::RoundToInt((Audio ? Audio->GetSfxVolume() : 0.85f) * 100.0f);
											return FText::FromString(FString::Printf(TEXT("%d%%"), Pct));
										})
									]
								]
							]
						]

						// Footer buttons
						+ SVerticalBox::Slot()
						.AutoHeight()
						.Padding(0.0f, 12.0f, 0.0f, 0.0f)
						[
							SNew(SHorizontalBox)
							+ SHorizontalBox::Slot()
							.FillWidth(1.0f)
							.Padding(0.0f, 0.0f, 8.0f, 0.0f)
							[
								SNew(SButton)
								.ButtonColorAndOpacity(ActiveBtnTint)
								.HAlign(HAlign_Center)
								.VAlign(VAlign_Center)
								.IsEnabled_Lambda([WeakPawn = OwnerPawn]()
								{
									const ASpaceArenaPawn* P = WeakPawn.Get();
									const UPopgunClientComponent* C = P ? P->GetPopgunClient() : nullptr;
									return C && C->IsConnected();
								})
								.OnClicked(this, &SSpaceArenaMenu::HandleResume)
								[
									SNew(STextBlock)
									.Font(FCoreStyle::GetDefaultFontStyle("Bold", 10))
									.ColorAndOpacity(FLinearColor::White)
									.Text(FText::FromString(TEXT("Resume Flight [Esc]")))
								]
							]
							+ SHorizontalBox::Slot()
							.AutoWidth()
							[
								SNew(SBox)
								.MinDesiredWidth(96.0f)
								[
									SNew(SButton)
									.ButtonColorAndOpacity(IdleBtnTint)
									.HAlign(HAlign_Center)
									.VAlign(VAlign_Center)
									.OnClicked(this, &SSpaceArenaMenu::HandleQuit)
									[
										SNew(STextBlock)
										.ColorAndOpacity(FLinearColor(0.95f, 0.70f, 0.70f, 1.0f))
										.Text(FText::FromString(TEXT("Quit")))
									]
								]
							]
						]
					]
				]
			]
		]
	];

	SyncFromPawn();
}

void SSpaceArenaMenu::SyncFromPawn()
{
	const ASpaceArenaPawn* Pawn = OwnerPawn.Get();
	if (!Pawn)
	{
		return;
	}

	if (UWorld* World = Pawn->GetWorld())
	{
		if (USpaceArenaAudioSubsystem* Audio = USpaceArenaAudioSubsystem::Get(World))
		{
			Audio->EnsureWorldAudio(World);
		}
	}

	if (PlayerNameBox.IsValid())
	{
		PlayerNameBox->SetText(FText::FromString(Pawn->GetPilotName()));
	}
	if (ServerAddressBox.IsValid())
	{
		ServerAddressBox->SetText(FText::FromString(Pawn->GetServerAddress()));
	}
	PendingBotSliderValue = static_cast<float>(Pawn->GetDesiredBotCount());
	PendingSensitivityValue = Pawn->GetMouseSensitivity();
}

FReply SSpaceArenaMenu::OnKeyDown(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent)
{
	TSharedRef<SSpaceArenaMenu> KeepAlive = SharedThis(this);
	const FKey Key = InKeyEvent.GetKey();
	if (Key == EKeys::Escape)
	{
		if (ASpaceArenaPawn* Pawn = OwnerPawn.Get())
		{
			Pawn->SetMenuVisible(false);
		}
		return FReply::Handled();
	}
	if (Key == EKeys::F3)
	{
		if (ASpaceArenaPawn* Pawn = OwnerPawn.Get())
		{
			Pawn->SetTelemetryVisible(!Pawn->IsTelemetryVisible());
		}
		return FReply::Handled();
	}
	return SCompoundWidget::OnKeyDown(MyGeometry, InKeyEvent);
}

FReply SSpaceArenaMenu::HandleConnectOrDisconnect()
{
	TSharedRef<SSpaceArenaMenu> KeepAlive = SharedThis(this);
	ASpaceArenaPawn* Pawn = OwnerPawn.Get();
	if (!Pawn)
	{
		return FReply::Handled();
	}

	const UPopgunClientComponent* Client = Pawn->GetPopgunClient();
	if (Client && (Client->IsConnected() || Client->IsConnecting()))
	{
		Pawn->DisconnectFromServer();
		return FReply::Handled();
	}

	if (PlayerNameBox.IsValid())
	{
		Pawn->SetPilotName(PlayerNameBox->GetText().ToString().TrimStartAndEnd().Left(24));
	}
	const FString Addr = ServerAddressBox.IsValid()
		? ServerAddressBox->GetText().ToString().TrimStartAndEnd()
		: Pawn->GetServerAddress();
	Pawn->ConnectToServer(Addr);
	return FReply::Handled();
}

FReply SSpaceArenaMenu::HandleResume()
{
	TSharedRef<SSpaceArenaMenu> KeepAlive = SharedThis(this);
	if (ASpaceArenaPawn* Pawn = OwnerPawn.Get())
	{
		Pawn->SetMenuVisible(false);
	}
	return FReply::Handled();
}

FReply SSpaceArenaMenu::HandleQuit()
{
	TSharedRef<SSpaceArenaMenu> KeepAlive = SharedThis(this);
	if (ASpaceArenaPawn* Pawn = OwnerPawn.Get())
	{
		Pawn->DisconnectFromServer();
	}
	FGenericPlatformMisc::RequestExit(false);
	return FReply::Handled();
}

FReply SSpaceArenaMenu::SelectShipClass(int32 ClassIndex)
{
	if (ASpaceArenaPawn* Pawn = OwnerPawn.Get())
	{
		Pawn->SetShipClass(ClassIndex);
	}
	return FReply::Handled();
}

FReply SSpaceArenaMenu::SelectBotDifficulty(int32 DifficultyIndex)
{
	if (ASpaceArenaPawn* Pawn = OwnerPawn.Get())
	{
		Pawn->SetBotDifficulty(DifficultyIndex);
	}
	return FReply::Handled();
}

FReply SSpaceArenaMenu::SelectWindowMode(int32 ModeIndex)
{
	if (UGameUserSettings* Settings = UGameUserSettings::GetGameUserSettings())
	{
		const EWindowMode::Type Mode = (ModeIndex == 2)
			? EWindowMode::Fullscreen
			: ((ModeIndex == 1) ? EWindowMode::WindowedFullscreen : EWindowMode::Windowed);
		Settings->SetFullscreenMode(Mode);
		Settings->ApplySettings(false);
	}
	return FReply::Handled();
}

FReply SSpaceArenaMenu::SelectResolution(int32 Width, int32 Height)
{
	if (UGameUserSettings* Settings = UGameUserSettings::GetGameUserSettings())
	{
		Settings->SetScreenResolution(FIntPoint(Width, Height));
		Settings->ApplySettings(false);
	}
	return FReply::Handled();
}

FReply SSpaceArenaMenu::HandlePrevTrack()
{
	if (const ASpaceArenaPawn* Pawn = OwnerPawn.Get())
	{
		if (USpaceArenaAudioSubsystem* Audio = USpaceArenaAudioSubsystem::Get(Pawn->GetWorld()))
		{
			Audio->PrevTrack();
		}
	}
	return FReply::Handled();
}

FReply SSpaceArenaMenu::HandleNextTrack()
{
	if (const ASpaceArenaPawn* Pawn = OwnerPawn.Get())
	{
		if (USpaceArenaAudioSubsystem* Audio = USpaceArenaAudioSubsystem::Get(Pawn->GetWorld()))
		{
			Audio->NextTrack();
		}
	}
	return FReply::Handled();
}

FReply SSpaceArenaMenu::HandleToggleMusicMute()
{
	if (const ASpaceArenaPawn* Pawn = OwnerPawn.Get())
	{
		if (USpaceArenaAudioSubsystem* Audio = USpaceArenaAudioSubsystem::Get(Pawn->GetWorld()))
		{
			Audio->ToggleMusicMuted();
		}
	}
	return FReply::Handled();
}

TSharedRef<SWidget> SSpaceArenaMenu::MakeSectionHeader(const FString& Title, const FLinearColor& Color) const
{
	return SNew(STextBlock)
		.Text(FText::FromString(Title))
		.ColorAndOpacity(Color)
		.Font(FCoreStyle::GetDefaultFontStyle("Bold", 10));
}

TSharedRef<SWidget> SSpaceArenaMenu::MakeChoiceButton(
	const FString& Label,
	TFunction<bool()> IsSelected,
	FOnClicked OnClicked
) const
{
	return SNew(SButton)
		.HAlign(HAlign_Center)
		.VAlign(VAlign_Center)
		.ButtonColorAndOpacity_Lambda([IsSelected = MoveTemp(IsSelected)]()
		{
			return IsSelected() ? FSlateColor(ActiveBtnTint) : FSlateColor(IdleBtnTint);
		})
		.OnClicked(OnClicked)
		[
			SNew(STextBlock)
			.Font(FCoreStyle::GetDefaultFontStyle("Regular", 9))
			.ColorAndOpacity(FLinearColor::White)
			.Text(FText::FromString(Label))
		];
}
