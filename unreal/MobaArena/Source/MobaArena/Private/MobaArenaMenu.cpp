#include "MobaArenaMenu.h"
#include "Styling/CoreStyle.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"

namespace
{
	const FLinearColor ScrimBg(0.01f, 0.02f, 0.05f, 0.74f);
	const FLinearColor GoldBorder(0.78f, 0.62f, 0.28f, 0.95f);
	const FLinearColor GoldDimBorder(0.46f, 0.37f, 0.19f, 0.80f);
	const FLinearColor ModalBg(0.04f, 0.07f, 0.13f, 0.96f);
	const FLinearColor CardBg(0.06f, 0.09f, 0.17f, 0.96f);
	const FLinearColor InsetBg(0.03f, 0.05f, 0.10f, 0.96f);
	const FLinearColor TitleGold(0.96f, 0.84f, 0.52f, 1.0f);
	const FLinearColor SubtitleGold(0.68f, 0.65f, 0.56f, 1.0f);
	const FLinearColor LabelColor(0.80f, 0.85f, 0.94f, 1.0f);
	const FLinearColor MutedText(0.60f, 0.68f, 0.80f, 1.0f);
	const FLinearColor AzureColor(0.24f, 0.80f, 1.0f, 1.0f);
	const FLinearColor CrimsonColor(0.96f, 0.32f, 0.28f, 1.0f);
	const FLinearColor GoldCtaBg(0.84f, 0.65f, 0.24f, 1.0f);
	const FLinearColor ObsidianText(0.05f, 0.06f, 0.09f, 1.0f);
	const FLinearColor PresetActiveBg(0.78f, 0.60f, 0.24f, 1.0f);
	const FLinearColor PresetIdleBg(0.12f, 0.16f, 0.24f, 1.0f);
	const FLinearColor SecondaryBtnBg(0.14f, 0.18f, 0.26f, 1.0f);
	const FLinearColor DangerBtnBg(0.28f, 0.11f, 0.14f, 1.0f);

	TSharedRef<SWidget> MakeSpecLine(const FString& Text)
	{
		return SNew(STextBlock)
			.Text(FText::FromString(Text))
			.Font(FCoreStyle::GetDefaultFontStyle("Regular", 10))
			.ColorAndOpacity(LabelColor)
			.AutoWrapText(true);
	}

	TSharedRef<SWidget> MakeKeyHintRow(const FString& Keys, const FString& Desc)
	{
		return SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.Padding(0.0f, 0.0f, 8.0f, 0.0f)
			[
				SNew(SBox)
				.WidthOverride(94.0f)
				[
					SNew(STextBlock)
					.Text(FText::FromString(Keys))
					.Font(FCoreStyle::GetDefaultFontStyle("Bold", 9))
					.ColorAndOpacity(TitleGold)
				]
			]
			+ SHorizontalBox::Slot()
			.FillWidth(1.0f)
			[
				SNew(STextBlock)
				.Text(FText::FromString(Desc))
				.Font(FCoreStyle::GetDefaultFontStyle("Regular", 9))
				.ColorAndOpacity(MutedText)
				.AutoWrapText(true)
			];
	}
}

void SMobaArenaMenu::Construct(const FArguments& InArgs)
{
	OnConnectDelegate = InArgs._OnConnect;
	OnResumeDelegate = InArgs._OnResume;
	OnDisconnectDelegate = InArgs._OnDisconnect;
	OnQuitDelegate = InArgs._OnQuit;
	bIsConnected = InArgs._bIsConnected;
	SelectedBotCount = FMath::Clamp(InArgs._InitialBotCount, 0, 9);

	const FSlateBrush* WhiteBrush = FCoreStyle::Get().GetBrush("GenericWhiteBox");

	ChildSlot
	[
		SNew(SBorder)
		.BorderImage(WhiteBrush)
		.BorderBackgroundColor(ScrimBg)
		.HAlign(HAlign_Center)
		.VAlign(VAlign_Center)
		[
			SNew(SBorder)
			.BorderImage(WhiteBrush)
			.BorderBackgroundColor(GoldBorder)
			.Padding(FMargin(2.0f))
			[
				SNew(SBorder)
				.BorderImage(WhiteBrush)
				.BorderBackgroundColor(ModalBg)
				.Padding(FMargin(28.0f, 22.0f))
				[
					SNew(SBox)
					.WidthOverride(960.0f)
					[
						SNew(SVerticalBox)

						// Top Header
						+ SVerticalBox::Slot()
						.AutoHeight()
						.HAlign(HAlign_Center)
						.Padding(0.0f, 0.0f, 0.0f, 3.0f)
						[
							SNew(STextBlock)
							.Text(FText::FromString(TEXT("RIFT OF RUNES")))
							.Font(FCoreStyle::GetDefaultFontStyle("Bold", 28))
							.ColorAndOpacity(TitleGold)
						]

						+ SVerticalBox::Slot()
						.AutoHeight()
						.HAlign(HAlign_Center)
						.Padding(0.0f, 0.0f, 0.0f, 14.0f)
						[
							SNew(STextBlock)
							.Text(FText::FromString(TEXT("CLASSIC ARCANE FANTASY MOBA  ·  POWERED BY POPGUN ENGINE")))
							.Font(FCoreStyle::GetDefaultFontStyle("Regular", 10))
							.ColorAndOpacity(SubtitleGold)
						]

						// Gold divider
						+ SVerticalBox::Slot()
						.AutoHeight()
						.Padding(0.0f, 0.0f, 0.0f, 18.0f)
						[
							SNew(SBox)
							.HeightOverride(1.0f)
							[
								SNew(SBorder)
								.BorderImage(WhiteBrush)
								.BorderBackgroundColor(GoldDimBorder)
							]
						]

						// Two-Column Body
						+ SVerticalBox::Slot()
						.AutoHeight()
						[
							SNew(SHorizontalBox)

							// Left Column (45%): Three-Lane Arena Overview + Controls
							+ SHorizontalBox::Slot()
							.FillWidth(0.45f)
							.Padding(0.0f, 0.0f, 14.0f, 0.0f)
							[
								SNew(SBorder)
								.BorderImage(WhiteBrush)
								.BorderBackgroundColor(GoldDimBorder)
								.Padding(FMargin(1.0f))
								[
									SNew(SBorder)
									.BorderImage(WhiteBrush)
									.BorderBackgroundColor(CardBg)
									.Padding(FMargin(18.0f, 16.0f))
									[
										SNew(SVerticalBox)

										+ SVerticalBox::Slot()
										.AutoHeight()
										.Padding(0.0f, 0.0f, 0.0f, 12.0f)
										[
											SNew(STextBlock)
											.Text(FText::FromString(TEXT("THREE-LANE ARENA  ·  120m × 120m")))
											.Font(FCoreStyle::GetDefaultFontStyle("Bold", 11))
											.ColorAndOpacity(TitleGold)
										]

										// Faction Banners Row
										+ SVerticalBox::Slot()
										.AutoHeight()
										.Padding(0.0f, 0.0f, 0.0f, 14.0f)
										[
											SNew(SHorizontalBox)
											+ SHorizontalBox::Slot()
											.FillWidth(1.0f)
											.Padding(0.0f, 0.0f, 5.0f, 0.0f)
											[
												SNew(SBorder)
												.BorderImage(WhiteBrush)
												.BorderBackgroundColor(FLinearColor(0.07f, 0.22f, 0.34f, 0.95f))
												.Padding(FMargin(8.0f, 6.0f))
												.HAlign(HAlign_Center)
												[
													SNew(STextBlock)
													.Text(FText::FromString(TEXT("AZURE SANCTUM")))
													.Font(FCoreStyle::GetDefaultFontStyle("Bold", 9))
													.ColorAndOpacity(AzureColor)
												]
											]
											+ SHorizontalBox::Slot()
											.AutoWidth()
											.VAlign(VAlign_Center)
											.Padding(4.0f, 0.0f)
											[
												SNew(STextBlock)
												.Text(FText::FromString(TEXT("VS")))
												.Font(FCoreStyle::GetDefaultFontStyle("Bold", 9))
												.ColorAndOpacity(SubtitleGold)
											]
											+ SHorizontalBox::Slot()
											.FillWidth(1.0f)
											.Padding(5.0f, 0.0f, 0.0f, 0.0f)
											[
												SNew(SBorder)
												.BorderImage(WhiteBrush)
												.BorderBackgroundColor(FLinearColor(0.32f, 0.09f, 0.11f, 0.95f))
												.Padding(FMargin(8.0f, 6.0f))
												.HAlign(HAlign_Center)
												[
													SNew(STextBlock)
													.Text(FText::FromString(TEXT("CRIMSON PACT")))
													.Font(FCoreStyle::GetDefaultFontStyle("Bold", 9))
													.ColorAndOpacity(CrimsonColor)
												]
											]
										]

										// Arena Specs
										+ SVerticalBox::Slot()
										.AutoHeight()
										.Padding(0.0f, 0.0f, 0.0f, 4.0f)
										[
											MakeSpecLine(TEXT("•  3 Stone Lanes & Arcane River"))
										]
										+ SVerticalBox::Slot()
										.AutoHeight()
										.Padding(0.0f, 0.0f, 0.0f, 4.0f)
										[
											MakeSpecLine(TEXT("•  6 Runic Claw Towers + 2 Nexus Cores"))
										]
										+ SVerticalBox::Slot()
										.AutoHeight()
										.Padding(0.0f, 0.0f, 0.0f, 4.0f)
										[
											MakeSpecLine(TEXT("•  4 Hero Abilities (Q/W/E/R) + Relic Shop"))
										]
										+ SVerticalBox::Slot()
										.AutoHeight()
										.Padding(0.0f, 0.0f, 0.0f, 14.0f)
										[
											MakeSpecLine(TEXT("•  60 Hz Authoritative Simulation + Fog of War"))
										]

										// Compact LoL Controls Cheat-Sheet
										+ SVerticalBox::Slot()
										.AutoHeight()
										[
											SNew(SBorder)
											.BorderImage(WhiteBrush)
											.BorderBackgroundColor(InsetBg)
											.Padding(FMargin(12.0f, 10.0f))
											[
												SNew(SVerticalBox)
												+ SVerticalBox::Slot()
												.AutoHeight()
												.Padding(0.0f, 0.0f, 0.0f, 6.0f)
												[
													SNew(STextBlock)
													.Text(FText::FromString(TEXT("CONTROLS")))
													.Font(FCoreStyle::GetDefaultFontStyle("Bold", 9))
													.ColorAndOpacity(SubtitleGold)
												]
												+ SVerticalBox::Slot().AutoHeight().Padding(0.0f, 2.0f)
												[
													MakeKeyHintRow(TEXT("RMB"), TEXT("Move / Minimap Move"))
												]
												+ SVerticalBox::Slot().AutoHeight().Padding(0.0f, 2.0f)
												[
													MakeKeyHintRow(TEXT("A + LMB / S"), TEXT("Attack-Move / Stop Position"))
												]
												+ SVerticalBox::Slot().AutoHeight().Padding(0.0f, 2.0f)
												[
													MakeKeyHintRow(TEXT("Q / W / E / R"), TEXT("Quick-Cast (Hold Aim, RMB Cancel)"))
												]
												+ SVerticalBox::Slot().AutoHeight().Padding(0.0f, 2.0f)
												[
													MakeKeyHintRow(TEXT("B / 1-4"), TEXT("Relic Shop & Quick Buy"))
												]
												+ SVerticalBox::Slot().AutoHeight().Padding(0.0f, 2.0f)
												[
													MakeKeyHintRow(TEXT("Space / Y"), TEXT("Center Champion / Lock Camera"))
												]
												+ SVerticalBox::Slot().AutoHeight().Padding(0.0f, 2.0f)
												[
													MakeKeyHintRow(TEXT("Edge / MMB"), TEXT("Pan Camera (Alt+LMB Trackpad)"))
												]
												+ SVerticalBox::Slot().AutoHeight().Padding(0.0f, 2.0f)
												[
													MakeKeyHintRow(TEXT("Wheel / - ="), TEXT("Zoom Camera (Close to Full Map)"))
												]
											]
										]
									]
								]
							]

							// Right Column (55%): Match & Bot Setup Form
							+ SHorizontalBox::Slot()
							.FillWidth(0.55f)
							[
								SNew(SBorder)
								.BorderImage(WhiteBrush)
								.BorderBackgroundColor(GoldDimBorder)
								.Padding(FMargin(1.0f))
								[
									SNew(SBorder)
									.BorderImage(WhiteBrush)
									.BorderBackgroundColor(CardBg)
									.Padding(FMargin(20.0f, 16.0f))
									[
										SNew(SVerticalBox)

										+ SVerticalBox::Slot()
										.AutoHeight()
										.Padding(0.0f, 0.0f, 0.0f, 12.0f)
										[
											SNew(STextBlock)
											.Text(FText::FromString(TEXT("MATCH & BOT SETUP")))
											.Font(FCoreStyle::GetDefaultFontStyle("Bold", 11))
											.ColorAndOpacity(TitleGold)
										]

										// Server Endpoint
										+ SVerticalBox::Slot()
										.AutoHeight()
										.Padding(0.0f, 0.0f, 0.0f, 4.0f)
										[
											SNew(STextBlock)
											.Text(FText::FromString(TEXT("SERVER ENDPOINT")))
											.Font(FCoreStyle::GetDefaultFontStyle("Bold", 9))
											.ColorAndOpacity(LabelColor)
										]

										+ SVerticalBox::Slot()
										.AutoHeight()
										.Padding(0.0f, 0.0f, 0.0f, 12.0f)
										[
											SAssignNew(ServerInput, SEditableTextBox)
											.Text(FText::FromString(InArgs._InitialServerAddress))
											.HintText(FText::FromString(TEXT("<YOUR_SERVER_HOST>:<PORT>")))
											.Font(FCoreStyle::GetDefaultFontStyle("Regular", 12))
										]

										// Champion Callsign
										+ SVerticalBox::Slot()
										.AutoHeight()
										.Padding(0.0f, 0.0f, 0.0f, 4.0f)
										[
											SNew(STextBlock)
											.Text(FText::FromString(TEXT("CHAMPION CALLSIGN")))
											.Font(FCoreStyle::GetDefaultFontStyle("Bold", 9))
											.ColorAndOpacity(LabelColor)
										]

										+ SVerticalBox::Slot()
										.AutoHeight()
										.Padding(0.0f, 0.0f, 0.0f, 8.0f)
										[
											SAssignNew(NameInput, SEditableTextBox)
											.Text(FText::FromString(InArgs._InitialPlayerName))
											.Font(FCoreStyle::GetDefaultFontStyle("Regular", 12))
										]

										// Team Assignment Badge
										+ SVerticalBox::Slot()
										.AutoHeight()
										.Padding(0.0f, 0.0f, 0.0f, 12.0f)
										[
											SNew(SBorder)
											.BorderImage(WhiteBrush)
											.BorderBackgroundColor(InsetBg)
											.Padding(FMargin(10.0f, 6.0f))
											[
												SNew(STextBlock)
												.Text(FText::FromString(TEXT("TEAM ASSIGNMENT:  AUTO-BALANCE (AZURE / CRIMSON)")))
												.Font(FCoreStyle::GetDefaultFontStyle("Bold", 9))
												.ColorAndOpacity(AzureColor)
											]
										]

										// AI Hero Bots Preset Row + Custom Count
										+ SVerticalBox::Slot()
										.AutoHeight()
										.Padding(0.0f, 0.0f, 0.0f, 5.0f)
										[
											SNew(STextBlock)
											.Text(FText::FromString(TEXT("AI HERO BOTS (0 - 9)")))
											.Font(FCoreStyle::GetDefaultFontStyle("Bold", 9))
											.ColorAndOpacity(LabelColor)
										]

										+ SVerticalBox::Slot()
										.AutoHeight()
										.Padding(0.0f, 0.0f, 0.0f, 14.0f)
										[
											SNew(SHorizontalBox)
											+ SHorizontalBox::Slot().FillWidth(1.0f).Padding(0.0f, 0.0f, 4.0f, 0.0f)
											[
												BuildBotPresetButton(TEXT("Solo 0"), 0)
											]
											+ SHorizontalBox::Slot().FillWidth(1.0f).Padding(2.0f, 0.0f)
											[
												BuildBotPresetButton(TEXT("2v2 (3)"), 3)
											]
											+ SHorizontalBox::Slot().FillWidth(1.0f).Padding(2.0f, 0.0f)
											[
												BuildBotPresetButton(TEXT("3v3 (5)"), 5)
											]
											+ SHorizontalBox::Slot().FillWidth(1.0f).Padding(2.0f, 0.0f, 6.0f, 0.0f)
											[
												BuildBotPresetButton(TEXT("5v5 (9)"), 9)
											]
											+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
											[
												SNew(SBox)
												.WidthOverride(56.0f)
												[
													SAssignNew(BotsInput, SEditableTextBox)
													.Text(FText::AsNumber(SelectedBotCount))
													.Font(FCoreStyle::GetDefaultFontStyle("Bold", 11))
													.OnTextChanged(this, &SMobaArenaMenu::HandleBotsTextChanged)
												]
											]
										]

										// Status Label
										+ SVerticalBox::Slot()
										.AutoHeight()
										.Padding(0.0f, 0.0f, 0.0f, 14.0f)
										[
											SAssignNew(StatusLabel, STextBlock)
											.Text(FText::FromString(TEXT("Enter a server endpoint and click Connect & Enter Rift.")))
											.Font(FCoreStyle::GetDefaultFontStyle("Regular", 10))
											.ColorAndOpacity(FLinearColor(0.58f, 0.80f, 0.96f, 1.0f))
											.AutoWrapText(true)
										]

										// Primary Gold CTA Button
										+ SVerticalBox::Slot()
										.AutoHeight()
										.Padding(0.0f, 0.0f, 0.0f, 8.0f)
										[
											SNew(SButton)
											.ButtonColorAndOpacity(GoldCtaBg)
											.ContentPadding(FMargin(14.0f, 11.0f))
											.HAlign(HAlign_Center)
											.OnClicked(this, &SMobaArenaMenu::HandleConnectClicked)
											[
												SNew(STextBlock)
												.Text(FText::FromString(TEXT("CONNECT & ENTER RIFT")))
												.Font(FCoreStyle::GetDefaultFontStyle("Bold", 12))
												.ColorAndOpacity(ObsidianText)
											]
										]

										// Resume + Disconnect Row (visible when connected)
										+ SVerticalBox::Slot()
										.AutoHeight()
										.Padding(0.0f, 0.0f, 0.0f, 8.0f)
										[
											SNew(SHorizontalBox)
											.Visibility_Lambda([this]() { return bIsConnected ? EVisibility::Visible : EVisibility::Collapsed; })
											+ SHorizontalBox::Slot()
											.FillWidth(1.0f)
											.Padding(0.0f, 0.0f, 4.0f, 0.0f)
											[
												SNew(SButton)
												.ButtonColorAndOpacity(SecondaryBtnBg)
												.ContentPadding(FMargin(10.0f, 8.0f))
												.HAlign(HAlign_Center)
												.OnClicked(this, &SMobaArenaMenu::HandleResumeClicked)
												[
													SNew(STextBlock)
													.Text(FText::FromString(TEXT("RESUME MATCH")))
													.Font(FCoreStyle::GetDefaultFontStyle("Bold", 10))
													.ColorAndOpacity(FLinearColor::White)
												]
											]
											+ SHorizontalBox::Slot()
											.FillWidth(1.0f)
											.Padding(4.0f, 0.0f, 0.0f, 0.0f)
											[
												SNew(SButton)
												.ButtonColorAndOpacity(SecondaryBtnBg)
												.ContentPadding(FMargin(10.0f, 8.0f))
												.HAlign(HAlign_Center)
												.OnClicked(this, &SMobaArenaMenu::HandleDisconnectClicked)
												[
													SNew(STextBlock)
													.Text(FText::FromString(TEXT("DISCONNECT")))
													.Font(FCoreStyle::GetDefaultFontStyle("Bold", 10))
													.ColorAndOpacity(FLinearColor::White)
												]
											]
										]

										// Exit to Desktop Button
										+ SVerticalBox::Slot()
										.AutoHeight()
										[
											SNew(SButton)
											.ButtonColorAndOpacity(DangerBtnBg)
											.ContentPadding(FMargin(10.0f, 7.0f))
											.HAlign(HAlign_Center)
											.OnClicked(this, &SMobaArenaMenu::HandleQuitClicked)
											[
												SNew(STextBlock)
												.Text(FText::FromString(TEXT("EXIT TO DESKTOP")))
												.Font(FCoreStyle::GetDefaultFontStyle("Bold", 10))
												.ColorAndOpacity(FLinearColor(0.92f, 0.78f, 0.78f, 1.0f))
											]
										]
									]
								]
							]
						]
					]
				]
			]
		]
	];
}

TSharedRef<SWidget> SMobaArenaMenu::BuildBotPresetButton(const FString& Label, int32 BotCount)
{
	return SNew(SButton)
		.ButtonColorAndOpacity_Lambda([this, BotCount]() -> FSlateColor
		{
			return FSlateColor((SelectedBotCount == BotCount) ? PresetActiveBg : PresetIdleBg);
		})
		.ContentPadding(FMargin(6.0f, 6.0f))
		.HAlign(HAlign_Center)
		.OnClicked(this, &SMobaArenaMenu::HandleBotPresetClicked, BotCount)
		[
			SNew(STextBlock)
			.Text(FText::FromString(Label))
			.Font(FCoreStyle::GetDefaultFontStyle("Bold", 9))
			.ColorAndOpacity_Lambda([this, BotCount]() -> FSlateColor
			{
				return FSlateColor((SelectedBotCount == BotCount) ? ObsidianText : LabelColor);
			})
		];
}

void SMobaArenaMenu::SetStatusText(const FString& InStatus, bool bIsError)
{
	if (StatusLabel.IsValid())
	{
		StatusLabel->SetText(FText::FromString(InStatus));
		StatusLabel->SetColorAndOpacity(bIsError
			? FLinearColor(1.0f, 0.42f, 0.36f, 1.0f)
			: FLinearColor(0.58f, 0.85f, 0.96f, 1.0f));
	}
}

void SMobaArenaMenu::SetConnectedState(bool bInConnected)
{
	bIsConnected = bInConnected;
}

FReply SMobaArenaMenu::HandleBotPresetClicked(int32 BotCount)
{
	SelectedBotCount = FMath::Clamp(BotCount, 0, 9);
	if (BotsInput.IsValid())
	{
		BotsInput->SetText(FText::AsNumber(SelectedBotCount));
	}
	return FReply::Handled();
}

void SMobaArenaMenu::HandleBotsTextChanged(const FText& NewText)
{
	const FString Raw = NewText.ToString().TrimStartAndEnd();
	if (Raw.IsEmpty())
	{
		return;
	}
	SelectedBotCount = FMath::Clamp(FCString::Atoi(*Raw), 0, 9);
}

FReply SMobaArenaMenu::HandleConnectClicked()
{
	const FString Server = ServerInput.IsValid() ? ServerInput->GetText().ToString().TrimStartAndEnd() : FString();
	if (Server.IsEmpty())
	{
		SetStatusText(TEXT("Enter <YOUR_SERVER_HOST>:<PORT> to connect."), true);
		return FReply::Handled();
	}

	const FString Name = NameInput.IsValid() ? NameInput->GetText().ToString().TrimStartAndEnd() : TEXT("Archmage");
	const int32 Bots = BotsInput.IsValid()
		? FMath::Clamp(FCString::Atoi(*BotsInput->GetText().ToString()), 0, 9)
		: SelectedBotCount;

	OnConnectDelegate.ExecuteIfBound(Server, Name.IsEmpty() ? TEXT("Archmage") : Name, Bots);
	return FReply::Handled();
}

FReply SMobaArenaMenu::HandleResumeClicked()
{
	OnResumeDelegate.ExecuteIfBound();
	return FReply::Handled();
}

FReply SMobaArenaMenu::HandleDisconnectClicked()
{
	OnDisconnectDelegate.ExecuteIfBound();
	return FReply::Handled();
}

FReply SMobaArenaMenu::HandleQuitClicked()
{
	OnQuitDelegate.ExecuteIfBound();
	return FReply::Handled();
}
