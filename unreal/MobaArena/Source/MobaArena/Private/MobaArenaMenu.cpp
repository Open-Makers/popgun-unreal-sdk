#include "MobaArenaMenu.h"
#include "Styling/CoreStyle.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"

void SMobaArenaMenu::Construct(const FArguments& InArgs)
{
	OnConnectDelegate = InArgs._OnConnect;
	OnResumeDelegate = InArgs._OnResume;
	OnDisconnectDelegate = InArgs._OnDisconnect;
	OnQuitDelegate = InArgs._OnQuit;
	bIsConnected = InArgs._bIsConnected;

	const FSlateBrush* WhiteBrush = FCoreStyle::Get().GetBrush("GenericWhiteBox");
	const FLinearColor OverlayBg(0.02f, 0.03f, 0.06f, 0.78f);
	const FLinearColor PanelBg(0.06f, 0.08f, 0.14f, 0.96f);
	const FLinearColor BorderGold(0.76f, 0.60f, 0.25f, 0.90f);
	const FLinearColor AccentBlue(0.16f, 0.44f, 0.82f, 1.0f);
	const FLinearColor MutedBtn(0.16f, 0.19f, 0.26f, 1.0f);

	ChildSlot
	[
		SNew(SBorder)
		.BorderImage(WhiteBrush)
		.BorderBackgroundColor(OverlayBg)
		.HAlign(HAlign_Center)
		.VAlign(VAlign_Center)
		[
			SNew(SBorder)
			.BorderImage(WhiteBrush)
			.BorderBackgroundColor(BorderGold)
			.Padding(FMargin(2.0f))
			[
				SNew(SBorder)
				.BorderImage(WhiteBrush)
				.BorderBackgroundColor(PanelBg)
				.Padding(FMargin(28.0f, 24.0f))
				[
					SNew(SBox)
					.WidthOverride(440.0f)
					[
						SNew(SVerticalBox)

						// Title
						+ SVerticalBox::Slot()
						.AutoHeight()
						.HAlign(HAlign_Center)
						.Padding(0.0f, 0.0f, 0.0f, 4.0f)
						[
							SNew(STextBlock)
							.Text(FText::FromString(TEXT("RIFT OF RUNES")))
							.Font(FCoreStyle::GetDefaultFontStyle("Bold", 26))
							.ColorAndOpacity(FLinearColor(0.96f, 0.82f, 0.42f, 1.0f))
						]

						+ SVerticalBox::Slot()
						.AutoHeight()
						.HAlign(HAlign_Center)
						.Padding(0.0f, 0.0f, 0.0f, 18.0f)
						[
							SNew(STextBlock)
							.Text(FText::FromString(TEXT("3-Lane Arcane MOBA — PopGun SDK Demo")))
							.Font(FCoreStyle::GetDefaultFontStyle("Regular", 11))
							.ColorAndOpacity(FLinearColor(0.62f, 0.72f, 0.86f, 1.0f))
						]

						// Server address
						+ SVerticalBox::Slot()
						.AutoHeight()
						.Padding(0.0f, 0.0f, 0.0f, 4.0f)
						[
							SNew(STextBlock)
							.Text(FText::FromString(TEXT("Server Address (host:port)")))
							.Font(FCoreStyle::GetDefaultFontStyle("Bold", 10))
							.ColorAndOpacity(FLinearColor(0.80f, 0.85f, 0.94f, 1.0f))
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

						// Player name
						+ SVerticalBox::Slot()
						.AutoHeight()
						.Padding(0.0f, 0.0f, 0.0f, 4.0f)
						[
							SNew(STextBlock)
							.Text(FText::FromString(TEXT("Champion Name")))
							.Font(FCoreStyle::GetDefaultFontStyle("Bold", 10))
							.ColorAndOpacity(FLinearColor(0.80f, 0.85f, 0.94f, 1.0f))
						]

						+ SVerticalBox::Slot()
						.AutoHeight()
						.Padding(0.0f, 0.0f, 0.0f, 12.0f)
						[
							SAssignNew(NameInput, SEditableTextBox)
							.Text(FText::FromString(InArgs._InitialPlayerName))
							.Font(FCoreStyle::GetDefaultFontStyle("Regular", 12))
						]

						// Bots
						+ SVerticalBox::Slot()
						.AutoHeight()
						.Padding(0.0f, 0.0f, 0.0f, 4.0f)
						[
							SNew(STextBlock)
							.Text(FText::FromString(TEXT("Bot Champions (0 - 10)")))
							.Font(FCoreStyle::GetDefaultFontStyle("Bold", 10))
							.ColorAndOpacity(FLinearColor(0.80f, 0.85f, 0.94f, 1.0f))
						]

						+ SVerticalBox::Slot()
						.AutoHeight()
						.Padding(0.0f, 0.0f, 0.0f, 16.0f)
						[
							SAssignNew(BotsInput, SEditableTextBox)
							.Text(FText::AsNumber(FMath::Clamp(InArgs._InitialBotCount, 0, 10)))
							.Font(FCoreStyle::GetDefaultFontStyle("Regular", 12))
						]

						// Status line
						+ SVerticalBox::Slot()
						.AutoHeight()
						.Padding(0.0f, 0.0f, 0.0f, 14.0f)
						[
							SAssignNew(StatusLabel, STextBlock)
							.Text(FText::FromString(TEXT("Enter a server endpoint and click Enter Rift.")))
							.Font(FCoreStyle::GetDefaultFontStyle("Regular", 10))
							.ColorAndOpacity(FLinearColor(0.58f, 0.78f, 0.96f, 1.0f))
							.AutoWrapText(true)
						]

						// Primary Connect Button
						+ SVerticalBox::Slot()
						.AutoHeight()
						.Padding(0.0f, 0.0f, 0.0f, 8.0f)
						[
							SNew(SButton)
							.ButtonColorAndOpacity(AccentBlue)
							.ContentPadding(FMargin(12.0f, 10.0f))
							.HAlign(HAlign_Center)
							.OnClicked(this, &SMobaArenaMenu::HandleConnectClicked)
							[
								SNew(STextBlock)
								.Text(FText::FromString(TEXT("ENTER RIFT (CONNECT)")))
								.Font(FCoreStyle::GetDefaultFontStyle("Bold", 12))
								.ColorAndOpacity(FLinearColor::White)
							]
						]

						// Resume + Disconnect Row
						+ SVerticalBox::Slot()
						.AutoHeight()
						.Padding(0.0f, 0.0f, 0.0f, 8.0f)
						[
							SNew(SHorizontalBox)
							+ SHorizontalBox::Slot()
							.FillWidth(1.0f)
							.Padding(0.0f, 0.0f, 4.0f, 0.0f)
							[
								SNew(SButton)
								.ButtonColorAndOpacity(MutedBtn)
								.ContentPadding(FMargin(10.0f, 8.0f))
								.HAlign(HAlign_Center)
								.IsEnabled_Lambda([this]() { return bIsConnected; })
								.OnClicked(this, &SMobaArenaMenu::HandleResumeClicked)
								[
									SNew(STextBlock)
									.Text(FText::FromString(TEXT("RESUME")))
									.Font(FCoreStyle::GetDefaultFontStyle("Bold", 11))
									.ColorAndOpacity(FLinearColor::White)
								]
							]
							+ SHorizontalBox::Slot()
							.FillWidth(1.0f)
							.Padding(4.0f, 0.0f, 0.0f, 0.0f)
							[
								SNew(SButton)
								.ButtonColorAndOpacity(MutedBtn)
								.ContentPadding(FMargin(10.0f, 8.0f))
								.HAlign(HAlign_Center)
								.IsEnabled_Lambda([this]() { return bIsConnected; })
								.OnClicked(this, &SMobaArenaMenu::HandleDisconnectClicked)
								[
									SNew(STextBlock)
									.Text(FText::FromString(TEXT("DISCONNECT")))
									.Font(FCoreStyle::GetDefaultFontStyle("Bold", 11))
									.ColorAndOpacity(FLinearColor::White)
								]
							]
						]

						// Quit Button
						+ SVerticalBox::Slot()
						.AutoHeight()
						.Padding(0.0f, 0.0f, 0.0f, 14.0f)
						[
							SNew(SButton)
							.ButtonColorAndOpacity(FLinearColor(0.32f, 0.12f, 0.14f, 1.0f))
							.ContentPadding(FMargin(10.0f, 8.0f))
							.HAlign(HAlign_Center)
							.OnClicked(this, &SMobaArenaMenu::HandleQuitClicked)
							[
								SNew(STextBlock)
								.Text(FText::FromString(TEXT("QUIT GAME")))
								.Font(FCoreStyle::GetDefaultFontStyle("Bold", 11))
								.ColorAndOpacity(FLinearColor::White)
							]
						]

						// Controls Legend
						+ SVerticalBox::Slot()
						.AutoHeight()
						[
							SNew(STextBlock)
							.Text(FText::FromString(TEXT("RMB: Move | Q/W/E/R: Target & Cast | B: Relic Shop (1-4 Buy) | Space: Center | Arrows/Edge/Minimap/Wheel: Camera | Esc: Menu")))
							.Font(FCoreStyle::GetDefaultFontStyle("Regular", 9))
							.ColorAndOpacity(FLinearColor(0.56f, 0.62f, 0.74f, 1.0f))
							.AutoWrapText(true)
						]
					]
				]
			]
		]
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

FReply SMobaArenaMenu::HandleConnectClicked()
{
	const FString Server = ServerInput.IsValid() ? ServerInput->GetText().ToString().TrimStartAndEnd() : FString();
	const FString Name = NameInput.IsValid() ? NameInput->GetText().ToString().TrimStartAndEnd() : TEXT("Archmage");
	const int32 Bots = BotsInput.IsValid()
		? FMath::Clamp(FCString::Atoi(*BotsInput->GetText().ToString()), 0, 10)
		: 5;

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
