#include "SpaceArenaMenu.h"
#include "Engine/Texture2D.h"
#include "Engine/World.h"
#include "GameFramework/GameUserSettings.h"
#include "GenericPlatform/GenericPlatformMisc.h"
#include "ImageUtils.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#if PLATFORM_MAC && !WITH_EDITOR
#include "Mac/MacSystemIncludes.h"
#endif
#include "PopgunClientComponent.h"
#include "SpaceArenaAudio.h"
#include "SpaceArenaKeybinds.h"
#include "SpaceArenaPawn.h"
#include "Styling/CoreStyle.h"
#include "Styling/SlateBrush.h"
#include "Styling/SlateTypes.h"
#include "UObject/StrongObjectPtr.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Widgets/Input/SSlider.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/Layout/SSpacer.h"
#include "Widgets/Layout/SWidgetSwitcher.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SOverlay.h"
#include "Widgets/Text/STextBlock.h"
#if WITH_DEV_AUTOMATION_TESTS
#include "Framework/Application/SlateApplication.h"
#include "Misc/AutomationTest.h"
#endif

namespace
{
	const FLinearColor MenuAccentTeal(0.24f, 0.86f, 0.82f, 1.0f);
	const FLinearColor MenuAccentTealBright(0.45f, 0.96f, 0.88f, 1.0f);
	const FLinearColor MenuAccentPink(0.96f, 0.38f, 0.72f, 1.0f);
	const FLinearColor MenuAmber(0.96f, 0.68f, 0.24f, 1.0f);
	const FLinearColor MenuRed(0.95f, 0.32f, 0.36f, 1.0f);
	const FLinearColor MenuNeutralStatus(0.62f, 0.71f, 0.80f, 1.0f);

	const FLinearColor MenuTextPrimary(0.94f, 0.97f, 1.0f, 1.0f);
	const FLinearColor MenuTextLabel(0.68f, 0.78f, 0.86f, 1.0f);
	const FLinearColor MenuTextMuted(0.48f, 0.58f, 0.66f, 1.0f);
	const FLinearColor MenuDarkText(0.03f, 0.08f, 0.11f, 1.0f);

	const FLinearColor MenuConsoleBg(0.028f, 0.052f, 0.085f, 0.96f);
	const FLinearColor MenuCardBg(0.045f, 0.082f, 0.125f, 0.92f);
	const FLinearColor MenuCardSelectedBg(0.065f, 0.200f, 0.235f, 0.95f);
	const FLinearColor MenuInputBg(0.022f, 0.042f, 0.072f, 1.0f);
	const FLinearColor MenuDimOverlayBg(0.010f, 0.018f, 0.038f, 0.56f);

	const FLinearColor MenuFrameBorder(0.16f, 0.34f, 0.42f, 0.78f);
	const FLinearColor MenuDividerColor(0.14f, 0.28f, 0.36f, 0.60f);
	const FLinearColor MenuKeyCapBg(0.055f, 0.105f, 0.145f, 0.95f);
	const FLinearColor MenuKeyCapBorder(0.24f, 0.52f, 0.58f, 0.85f);
	const FLinearColor MenuFocusRing(0.82f, 0.98f, 1.0f, 1.0f);

	const FLinearColor MenuActiveBtnBg(0.12f, 0.36f, 0.42f, 1.0f);
	const FLinearColor MenuIdleBtnBg(0.055f, 0.095f, 0.140f, 0.95f);
	const FLinearColor MenuDangerBtnBg(0.30f, 0.09f, 0.12f, 0.95f);
	const FLinearColor MenuDangerBorder(0.85f, 0.28f, 0.34f, 0.90f);
	const FLinearColor MenuDangerText(0.96f, 0.64f, 0.66f, 1.0f);

	constexpr float MenuLabelColumnWidth = 132.0f;

	const FSlateBrush* MenuGetWhiteBrush()
	{
		return FCoreStyle::Get().GetBrush(TEXT("GenericWhiteBox"));
	}

	const FButtonStyle& MenuGetFlatButtonStyle()
	{
		static const FButtonStyle Style = []()
		{
			FSlateBrush NoDraw;
			NoDraw.DrawAs = ESlateBrushDrawType::NoDrawType;
			return FButtonStyle()
				.SetNormal(NoDraw)
				.SetHovered(NoDraw)
				.SetPressed(NoDraw)
				.SetDisabled(NoDraw)
				.SetNormalPadding(FMargin(0.0f))
				.SetPressedPadding(FMargin(0.0f));
		}();
		return Style;
	}

	FLinearColor MenuResolveConnectionColor(const UPopgunClientComponent* Client)
	{
		if (!Client)
		{
			return MenuNeutralStatus;
		}
		if (Client->IsConnected())
		{
			return MenuAccentTealBright;
		}
		if (Client->IsConnecting())
		{
			return MenuAmber;
		}
		const FString StatusText = Client->GetStatusText();
		if (StatusText.Contains(TEXT("mismatch"), ESearchCase::IgnoreCase)
			|| StatusText.StartsWith(TEXT("rejected"), ESearchCase::IgnoreCase)
			|| StatusText.Contains(TEXT("error"), ESearchCase::IgnoreCase))
		{
			return MenuRed;
		}
		return MenuNeutralStatus;
	}

	FString MenuFormatBuildVersion(const FString& RawVersion)
	{
		const FString Trimmed = RawVersion.TrimStartAndEnd();
		if (Trimmed.IsEmpty()
			|| Trimmed == TEXT("1.0")
			|| Trimmed == TEXT("1.0.0")
			|| Trimmed == TEXT("1.0.0.0"))
		{
			return FString();
		}
		if (Trimmed.StartsWith(TEXT("v"), ESearchCase::IgnoreCase))
		{
			return TEXT("v") + Trimmed.Mid(1);
		}
		return TEXT("v") + Trimmed;
	}

	FString MenuGetBuildVersionLabel()
	{
#if PLATFORM_MAC && !WITH_EDITOR
		// build-dmg.sh rewrites CFBundleShortVersionString on cached macOS bundles at tag time.
		if (CFBundleRef Bundle = CFBundleGetMainBundle())
		{
			const CFTypeRef Val = CFBundleGetValueForInfoDictionaryKey(Bundle, CFSTR("CFBundleShortVersionString"));
			if (Val != nullptr && CFGetTypeID(Val) == CFStringGetTypeID())
			{
				char Buf[128] = {};
				if (CFStringGetCString(static_cast<CFStringRef>(Val), Buf, sizeof(Buf), kCFStringEncodingUTF8))
				{
					const FString Formatted = MenuFormatBuildVersion(UTF8_TO_TCHAR(Buf));
					if (!Formatted.IsEmpty())
					{
						return Formatted;
					}
				}
			}
		}
#endif
		FString ProjectVersion;
		if (GConfig && GConfig->GetString(
			TEXT("/Script/EngineSettings.GeneralProjectSettings"),
			TEXT("ProjectVersion"),
			ProjectVersion,
			GGameIni))
		{
			const FString Formatted = MenuFormatBuildVersion(ProjectVersion);
			if (!Formatted.IsEmpty())
			{
				return Formatted;
			}
		}
		return TEXT("dev");
	}

	TSharedRef<SWidget> MenuMakeDivider()
	{
		return SNew(SBox)
			.HeightOverride(1.0f)
			[
				SNew(SBorder)
				.BorderImage(MenuGetWhiteBrush())
				.BorderBackgroundColor(MenuDividerColor)
			];
	}

	TSharedRef<SWidget> MenuMakeKeyCap(const FString& KeyText, bool bDarkOnTeal = false)
	{
		const FLinearColor BorderColor = bDarkOnTeal
			? FLinearColor(0.04f, 0.16f, 0.18f, 0.75f)
			: MenuKeyCapBorder;
		const FLinearColor FillColor = bDarkOnTeal
			? FLinearColor(0.04f, 0.16f, 0.18f, 0.14f)
			: MenuKeyCapBg;
		const FLinearColor TextColor = bDarkOnTeal ? MenuDarkText : MenuTextPrimary;

		return SNew(SBorder)
			.BorderImage(MenuGetWhiteBrush())
			.BorderBackgroundColor(BorderColor)
			.Padding(FMargin(1.0f))
			[
				SNew(SBorder)
				.BorderImage(MenuGetWhiteBrush())
				.BorderBackgroundColor(FillColor)
				.Padding(FMargin(6.0f, 1.5f))
				[
					SNew(STextBlock)
					.Font(FCoreStyle::GetDefaultFontStyle("Bold", 8))
					.ColorAndOpacity(TextColor)
					.Text(FText::FromString(KeyText))
				]
			];
	}

	TSharedRef<SWidget> MenuMakeKeyCombo(const TCHAR* KeysText)
	{
		TArray<FString> Parts;
		FString(KeysText).ParseIntoArray(Parts, TEXT(" / "), true);

		TSharedRef<SHorizontalBox> Row = SNew(SHorizontalBox);
		for (int32 PartIdx = 0; PartIdx < Parts.Num(); ++PartIdx)
		{
			if (PartIdx > 0)
			{
				Row->AddSlot()
					.AutoWidth()
					.VAlign(VAlign_Center)
					.Padding(4.0f, 0.0f)
					[
						SNew(STextBlock)
						.Font(FCoreStyle::GetDefaultFontStyle("Regular", 9))
						.ColorAndOpacity(MenuTextMuted)
						.Text(FText::FromString(TEXT("/")))
					];
			}
			Row->AddSlot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				[
					MenuMakeKeyCap(Parts[PartIdx])
				];
		}
		return Row;
	}

	TSharedRef<SWidget> MenuWrapFocusableButton(
		TSharedRef<SButton> Button,
		TFunction<FLinearColor()> BorderColorFn
	)
	{
		const TWeakPtr<SButton> WeakBtn = Button;
		return SNew(SBorder)
			.BorderImage(MenuGetWhiteBrush())
			.Padding(FMargin(1.0f))
			.BorderBackgroundColor_Lambda([WeakBtn, Fn = MoveTemp(BorderColorFn)]()
			{
				if (const TSharedPtr<SButton> Pinned = WeakBtn.Pin())
				{
					if (Pinned->HasKeyboardFocus())
					{
						return FSlateColor(MenuFocusRing);
					}
					if (Pinned->IsHovered())
					{
						return FSlateColor(MenuAccentTealBright);
					}
				}
				return FSlateColor(Fn());
			})
			[
				Button
			];
	}

	struct FMenuShipIconAsset
	{
		TStrongObjectPtr<UTexture2D> Texture;
		FSlateBrush Brush;
	};

	const TCHAR* MenuShipIconRelativePath(int32 ClassIndex)
	{
		switch (ClassIndex)
		{
		case 0:
			return TEXT("UI/ShipIcon_Viper.png");
		case 1:
			return TEXT("UI/ShipIcon_Nova.png");
		case 2:
			return TEXT("UI/ShipIcon_Wraith.png");
		default:
			return TEXT("UI/ShipIcon_Bastion.png");
		}
	}

	TSharedPtr<FMenuShipIconAsset> MenuLoadShipIconAsset(int32 ClassIndex)
	{
		const FString IconPath = FPaths::ProjectContentDir() / MenuShipIconRelativePath(ClassIndex);
		TArray<uint8> FileBytes;
		if (!FFileHelper::LoadFileToArray(FileBytes, *IconPath) || FileBytes.IsEmpty())
		{
			return nullptr;
		}
		UTexture2D* IconTex = FImageUtils::ImportBufferAsTexture2D(FileBytes);
		if (!IconTex)
		{
			return nullptr;
		}
		IconTex->LODGroup = TEXTUREGROUP_UI;
		IconTex->AddressX = TA_Clamp;
		IconTex->AddressY = TA_Clamp;
		IconTex->Filter = TF_Bilinear;
		IconTex->SRGB = true;
		IconTex->UpdateResource();

		TSharedRef<FMenuShipIconAsset> Asset = MakeShared<FMenuShipIconAsset>();
		Asset->Texture.Reset(IconTex);
		Asset->Brush.SetResourceObject(IconTex);
		Asset->Brush.ImageSize = FVector2D(34.0, 34.0);
		Asset->Brush.DrawAs = ESlateBrushDrawType::Image;
		Asset->Brush.Tiling = ESlateBrushTileType::NoTile;
		return Asset;
	}

	// Fallback geometric hull silhouettes rendered with Slate boxes when PNG icons are unavailable.
	TSharedRef<SWidget> MenuBuildShipSilhouetteFallback(int32 ClassIndex, TWeakObjectPtr<ASpaceArenaPawn> WeakPawn)
	{
		TSharedRef<SOverlay> Overlay = SNew(SOverlay);
		auto AddBar = [&Overlay, ClassIndex, WeakPawn](
			float Width,
			float Height,
			EHorizontalAlignment HAlign,
			EVerticalAlignment VAlign,
			const FMargin& Pad
		)
		{
			Overlay->AddSlot()
				.HAlign(HAlign)
				.VAlign(VAlign)
				.Padding(Pad)
				[
					SNew(SBox)
					.WidthOverride(Width)
					.HeightOverride(Height)
					[
						SNew(SBorder)
						.BorderImage(MenuGetWhiteBrush())
						.BorderBackgroundColor_Lambda([WeakPawn, ClassIndex]()
						{
							const ASpaceArenaPawn* P = WeakPawn.Get();
							const bool bSel = P && P->GetShipClass() == ClassIndex;
							return FSlateColor(bSel ? MenuAccentTealBright : MenuTextLabel);
						})
					]
				];
		};

		switch (ClassIndex)
		{
		case 0: // Viper: narrow delta interceptor
			AddBar(2.0f, 6.0f, HAlign_Center, VAlign_Top, FMargin(0.0f, 2.0f, 0.0f, 0.0f));
			AddBar(5.0f, 26.0f, HAlign_Center, VAlign_Center, FMargin(0.0f));
			AddBar(18.0f, 4.0f, HAlign_Center, VAlign_Center, FMargin(0.0f, 4.0f, 0.0f, 0.0f));
			AddBar(30.0f, 5.0f, HAlign_Center, VAlign_Bottom, FMargin(0.0f, 0.0f, 0.0f, 5.0f));
			AddBar(12.0f, 3.0f, HAlign_Center, VAlign_Bottom, FMargin(0.0f, 0.0f, 0.0f, 1.0f));
			break;
		case 1: // Nova: tri-prong heavy fighter
			AddBar(6.0f, 26.0f, HAlign_Center, VAlign_Center, FMargin(0.0f));
			AddBar(3.0f, 16.0f, HAlign_Left, VAlign_Center, FMargin(8.0f, 2.0f, 0.0f, 0.0f));
			AddBar(3.0f, 16.0f, HAlign_Right, VAlign_Center, FMargin(0.0f, 2.0f, 8.0f, 0.0f));
			AddBar(30.0f, 5.0f, HAlign_Center, VAlign_Bottom, FMargin(0.0f, 0.0f, 0.0f, 7.0f));
			AddBar(3.0f, 10.0f, HAlign_Left, VAlign_Bottom, FMargin(3.0f, 0.0f, 0.0f, 4.0f));
			AddBar(3.0f, 10.0f, HAlign_Right, VAlign_Bottom, FMargin(0.0f, 0.0f, 3.0f, 4.0f));
			break;
		case 2: // Wraith: swept-wing stealth arrowhead
			AddBar(4.0f, 18.0f, HAlign_Center, VAlign_Top, FMargin(0.0f, 2.0f, 0.0f, 0.0f));
			AddBar(14.0f, 5.0f, HAlign_Center, VAlign_Center, FMargin(0.0f, 2.0f, 0.0f, 0.0f));
			AddBar(36.0f, 4.0f, HAlign_Center, VAlign_Bottom, FMargin(0.0f, 0.0f, 0.0f, 7.0f));
			AddBar(4.0f, 8.0f, HAlign_Left, VAlign_Bottom, FMargin(2.0f, 0.0f, 0.0f, 3.0f));
			AddBar(4.0f, 8.0f, HAlign_Right, VAlign_Bottom, FMargin(0.0f, 0.0f, 2.0f, 3.0f));
			break;
		default: // Bastion: heavy armored gunship
			AddBar(12.0f, 28.0f, HAlign_Center, VAlign_Center, FMargin(0.0f));
			AddBar(7.0f, 20.0f, HAlign_Left, VAlign_Center, FMargin(4.0f, 2.0f, 0.0f, 0.0f));
			AddBar(7.0f, 20.0f, HAlign_Right, VAlign_Center, FMargin(0.0f, 2.0f, 4.0f, 0.0f));
			AddBar(32.0f, 6.0f, HAlign_Center, VAlign_Center, FMargin(0.0f, 2.0f, 0.0f, 0.0f));
			AddBar(18.0f, 4.0f, HAlign_Center, VAlign_Bottom, FMargin(0.0f, 0.0f, 0.0f, 1.0f));
			break;
		}

		return SNew(SBox)
			.WidthOverride(42.0f)
			.HeightOverride(34.0f)
			[
				Overlay
			];
	}

	// Top-down ship silhouette rendered from Content/UI/ShipIcon_<Name>.png, with Slate-box fallback.
	TSharedRef<SWidget> MenuBuildShipSilhouette(int32 ClassIndex, TWeakObjectPtr<ASpaceArenaPawn> WeakPawn)
	{
		if (TSharedPtr<FMenuShipIconAsset> IconAsset = MenuLoadShipIconAsset(ClassIndex))
		{
			return SNew(SBox)
				.WidthOverride(42.0f)
				.HeightOverride(34.0f)
				.HAlign(HAlign_Center)
				.VAlign(VAlign_Center)
				[
					SNew(SBox)
					.WidthOverride(34.0f)
					.HeightOverride(34.0f)
					[
						SNew(SImage)
						.Image_Lambda([IconAsset]() -> const FSlateBrush*
						{
							return &IconAsset->Brush;
						})
						.ColorAndOpacity_Lambda([WeakPawn, ClassIndex]()
						{
							const ASpaceArenaPawn* P = WeakPawn.Get();
							const bool bSel = P && P->GetShipClass() == ClassIndex;
							return FSlateColor(bSel ? MenuAccentTealBright : MenuTextLabel);
						})
					]
				];
		}

		return MenuBuildShipSilhouetteFallback(ClassIndex, WeakPawn);
	}
}

void SSpaceArenaMenu::Construct(const FArguments& InArgs)
{
	OwnerPawn = InArgs._OwnerPawn;
	if (ASpaceArenaPawn* Pawn = OwnerPawn.Get())
	{
		PendingBotSliderValue = static_cast<float>(Pawn->GetDesiredBotCount());
		PendingSensitivityValue = Pawn->GetMouseSensitivity();
	}

	const FSlateBrush* WhiteBrush = MenuGetWhiteBrush();

	ChildSlot
	[
		SNew(SBorder)
		.BorderImage(WhiteBrush)
		.BorderBackgroundColor(MenuDimOverlayBg)
		.HAlign(HAlign_Center)
		.VAlign(VAlign_Center)
		.Padding(FMargin(24.0f))
		[
			SNew(SOverlay)

			// Main console frame
			+ SOverlay::Slot()
			[
				SNew(SBorder)
				.BorderImage(WhiteBrush)
				.BorderBackgroundColor(MenuFrameBorder)
				.Padding(FMargin(1.0f))
				[
					SNew(SBorder)
					.BorderImage(WhiteBrush)
					.BorderBackgroundColor(MenuConsoleBg)
					[
						SNew(SBox)
						.WidthOverride(920.0f)
						.MaxDesiredHeight(620.0f)
						[
							SNew(SVerticalBox)

							// Fixed header
							+ SVerticalBox::Slot()
							.AutoHeight()
							[
								BuildHeader()
							]

							+ SVerticalBox::Slot()
							.AutoHeight()
							[
								MenuMakeDivider()
							]

							// Fixed tab bar
							+ SVerticalBox::Slot()
							.AutoHeight()
							[
								BuildTabBar()
							]

							+ SVerticalBox::Slot()
							.AutoHeight()
							[
								MenuMakeDivider()
							]

							// Scrollable tab content
							+ SVerticalBox::Slot()
							.FillHeight(1.0f)
							.Padding(28.0f, 18.0f, 28.0f, 18.0f)
							[
								SAssignNew(TabScrollBox, SScrollBox)
								+ SScrollBox::Slot()
								[
									SNew(SWidgetSwitcher)
									.WidgetIndex_Lambda([this]()
									{
										return static_cast<int32>(ActiveTab);
									})
									+ SWidgetSwitcher::Slot() [ BuildSessionTab() ]
									+ SWidgetSwitcher::Slot() [ BuildControlsTab() ]
									+ SWidgetSwitcher::Slot() [ BuildDisplayTab() ]
									+ SWidgetSwitcher::Slot() [ BuildAudioTab() ]
									+ SWidgetSwitcher::Slot() [ BuildBotsTab() ]
									+ SWidgetSwitcher::Slot() [ BuildKeybindsTab() ]
								]
							]

							+ SVerticalBox::Slot()
							.AutoHeight()
							[
								MenuMakeDivider()
							]

							// Fixed footer
							+ SVerticalBox::Slot()
							.AutoHeight()
							[
								BuildFooter()
							]
						]
					]
				]
			]

			// Holographic corner accents (top-left and bottom-right)
			+ SOverlay::Slot()
			.HAlign(HAlign_Left)
			.VAlign(VAlign_Top)
			[
				SNew(SBox)
				.WidthOverride(26.0f)
				.HeightOverride(2.0f)
				[
					SNew(SBorder)
					.BorderImage(WhiteBrush)
					.BorderBackgroundColor(MenuAccentTealBright)
				]
			]
			+ SOverlay::Slot()
			.HAlign(HAlign_Left)
			.VAlign(VAlign_Top)
			[
				SNew(SBox)
				.WidthOverride(2.0f)
				.HeightOverride(26.0f)
				[
					SNew(SBorder)
					.BorderImage(WhiteBrush)
					.BorderBackgroundColor(MenuAccentTealBright)
				]
			]
			+ SOverlay::Slot()
			.HAlign(HAlign_Right)
			.VAlign(VAlign_Bottom)
			[
				SNew(SBox)
				.WidthOverride(26.0f)
				.HeightOverride(2.0f)
				[
					SNew(SBorder)
					.BorderImage(WhiteBrush)
					.BorderBackgroundColor(MenuAccentTealBright)
				]
			]
			+ SOverlay::Slot()
			.HAlign(HAlign_Right)
			.VAlign(VAlign_Bottom)
			[
				SNew(SBox)
				.WidthOverride(2.0f)
				.HeightOverride(26.0f)
				[
					SNew(SBorder)
					.BorderImage(WhiteBrush)
					.BorderBackgroundColor(MenuAccentTealBright)
				]
			]
		]
	];

	SyncFromPawn();
}

TSharedRef<SWidget> SSpaceArenaMenu::BuildHeader() const
{
	return SNew(SBox)
		.Padding(FMargin(28.0f, 18.0f, 28.0f, 14.0f))
		[
			SNew(SHorizontalBox)

			+ SHorizontalBox::Slot()
			.FillWidth(1.0f)
			.VAlign(VAlign_Center)
			[
				SNew(SVerticalBox)
				+ SVerticalBox::Slot()
				.AutoHeight()
				.Padding(0.0f, 0.0f, 0.0f, 2.0f)
				[
					SNew(STextBlock)
					.Font(FCoreStyle::GetDefaultFontStyle("Bold", 9))
					.ColorAndOpacity(MenuAccentTeal)
					.Text_Lambda([WeakPawn = OwnerPawn]()
					{
						const ASpaceArenaPawn* P = WeakPawn.Get();
						return (P && P->IsCarriersAssault())
							? FText::FromString(TEXT("/// CARRIER ASSAULT"))
							: FText::FromString(TEXT("/// SPACE ARENA"));
					})
				]
				+ SVerticalBox::Slot()
				.AutoHeight()
				[
					SNew(STextBlock)
					.Font(FCoreStyle::GetDefaultFontStyle("Bold", 20))
					.ColorAndOpacity(MenuTextPrimary)
					.Text(FText::FromString(TEXT("POPGUN SPACE ARENA")))
				]
			]

			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			[
				SNew(SHorizontalBox)
				.Visibility_Lambda([WeakPawn = OwnerPawn]()
				{
					const ASpaceArenaPawn* P = WeakPawn.Get();
					const UPopgunClientComponent* C = P ? P->GetPopgunClient() : nullptr;
					return (C && C->IsConnected()) ? EVisibility::Visible : EVisibility::Collapsed;
				})
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(0.0f, 0.0f, 7.0f, 0.0f)
				[
					SNew(SBox)
					.WidthOverride(7.0f)
					.HeightOverride(7.0f)
					[
						SNew(SBorder)
						.BorderImage(MenuGetWhiteBrush())
						.BorderBackgroundColor(MenuAmber)
					]
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				[
					SNew(STextBlock)
					.Font(FCoreStyle::GetDefaultFontStyle("Bold", 10))
					.ColorAndOpacity(MenuAmber)
					.Text(FText::FromString(TEXT("MATCH IN PROGRESS")))
				]
			]
		];
}

TSharedRef<SWidget> SSpaceArenaMenu::BuildTabBar()
{
	return SNew(SBox)
		.Padding(FMargin(28.0f, 0.0f))
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().FillWidth(1.0f) [ BuildTabButton(ESpaceArenaMenuTab::Session, TEXT("SESSION")) ]
			+ SHorizontalBox::Slot().FillWidth(1.0f) [ BuildTabButton(ESpaceArenaMenuTab::Controls, TEXT("CONTROLS")) ]
			+ SHorizontalBox::Slot().FillWidth(1.0f) [ BuildTabButton(ESpaceArenaMenuTab::Display, TEXT("DISPLAY")) ]
			+ SHorizontalBox::Slot().FillWidth(1.0f) [ BuildTabButton(ESpaceArenaMenuTab::Audio, TEXT("AUDIO")) ]
			+ SHorizontalBox::Slot().FillWidth(1.0f) [ BuildTabButton(ESpaceArenaMenuTab::Bots, TEXT("BOTS")) ]
			+ SHorizontalBox::Slot().FillWidth(1.15f) [ BuildTabButton(ESpaceArenaMenuTab::Keybinds, TEXT("KEYBINDS"), TEXT("F1")) ]
		];
}

TSharedRef<SWidget> SSpaceArenaMenu::BuildTabButton(ESpaceArenaMenuTab Tab, const FString& Label, const TCHAR* KeyHint)
{
	TSharedRef<SHorizontalBox> LabelRow = SNew(SHorizontalBox)
		+ SHorizontalBox::Slot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		[
			SNew(STextBlock)
			.Font(FCoreStyle::GetDefaultFontStyle("Bold", 10))
			.Text(FText::FromString(Label))
			.ColorAndOpacity_Lambda([this, Tab]()
			{
				return (ActiveTab == Tab)
					? FSlateColor(MenuAccentTealBright)
					: FSlateColor(MenuTextLabel);
			})
		];

	if (KeyHint != nullptr)
	{
		LabelRow->AddSlot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(8.0f, 0.0f, 0.0f, 0.0f)
			[
				MenuMakeKeyCap(FString(KeyHint))
			];
	}

	TSharedRef<SButton> Btn = SNew(SButton)
		.ButtonStyle(&MenuGetFlatButtonStyle())
		.ContentPadding(FMargin(0.0f))
		.OnClicked(this, &SSpaceArenaMenu::SelectTab, Tab)
		[
			SNew(SBorder)
			.BorderImage(MenuGetWhiteBrush())
			.BorderBackgroundColor_Lambda([this, Tab]()
			{
				return (ActiveTab == Tab)
					? FSlateColor(FLinearColor(0.06f, 0.18f, 0.21f, 0.55f))
					: FSlateColor(FLinearColor::Transparent);
			})
			[
				SNew(SVerticalBox)
				+ SVerticalBox::Slot()
				.AutoHeight()
				.HAlign(HAlign_Center)
				.Padding(FMargin(8.0f, 11.0f))
				[
					LabelRow
				]
				+ SVerticalBox::Slot()
				.AutoHeight()
				[
					SNew(SBox)
					.HeightOverride(2.0f)
					[
						SNew(SBorder)
						.BorderImage(MenuGetWhiteBrush())
						.BorderBackgroundColor_Lambda([this, Tab]()
						{
							return (ActiveTab == Tab)
								? FSlateColor(MenuAccentTealBright)
								: FSlateColor(FLinearColor::Transparent);
						})
					]
				]
			]
		];

	const TWeakPtr<SButton> WeakBtn = Btn;
	return SNew(SBorder)
		.BorderImage(MenuGetWhiteBrush())
		.Padding(FMargin(1.0f, 1.0f, 1.0f, 0.0f))
		.BorderBackgroundColor_Lambda([WeakBtn]()
		{
			if (const TSharedPtr<SButton> Pinned = WeakBtn.Pin())
			{
				if (Pinned->HasKeyboardFocus())
				{
					return FSlateColor(MenuFocusRing);
				}
			}
			return FSlateColor(FLinearColor::Transparent);
		})
		[
			Btn
		];
}

TSharedRef<SWidget> SSpaceArenaMenu::BuildFooter()
{
	TSharedRef<SButton> QuitBtn = SNew(SButton)
		.ButtonStyle(&MenuGetFlatButtonStyle())
		.ContentPadding(FMargin(0.0f))
		.OnClicked(this, &SSpaceArenaMenu::HandleQuit)
		[
			SNew(SBorder)
			.BorderImage(MenuGetWhiteBrush())
			.BorderBackgroundColor(MenuIdleBtnBg)
			.HAlign(HAlign_Center)
			.VAlign(VAlign_Center)
			.Padding(FMargin(24.0f, 10.0f))
			[
				SNew(STextBlock)
				.Font(FCoreStyle::GetDefaultFontStyle("Bold", 10))
				.ColorAndOpacity(MenuDangerText)
				.Text(FText::FromString(TEXT("QUIT")))
			]
		];

	TSharedRef<SButton> ResumeBtn = SNew(SButton)
		.ButtonStyle(&MenuGetFlatButtonStyle())
		.ContentPadding(FMargin(0.0f))
		.IsEnabled_Lambda([WeakPawn = OwnerPawn]()
		{
			const ASpaceArenaPawn* P = WeakPawn.Get();
			const UPopgunClientComponent* C = P ? P->GetPopgunClient() : nullptr;
			return C && C->IsConnected();
		})
		.OnClicked(this, &SSpaceArenaMenu::HandleResume)
		[
			SNew(SBorder)
			.BorderImage(MenuGetWhiteBrush())
			.Padding(FMargin(22.0f, 10.0f))
			.BorderBackgroundColor_Lambda([WeakPawn = OwnerPawn]()
			{
				const ASpaceArenaPawn* P = WeakPawn.Get();
				const UPopgunClientComponent* C = P ? P->GetPopgunClient() : nullptr;
				return (C && C->IsConnected())
					? FSlateColor(MenuAccentTealBright)
					: FSlateColor(MenuIdleBtnBg);
			})
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(0.0f, 0.0f, 10.0f, 0.0f)
				[
					SNew(STextBlock)
					.Font(FCoreStyle::GetDefaultFontStyle("Bold", 10))
					.ColorAndOpacity_Lambda([WeakPawn = OwnerPawn]()
					{
						const ASpaceArenaPawn* P = WeakPawn.Get();
						const UPopgunClientComponent* C = P ? P->GetPopgunClient() : nullptr;
						return (C && C->IsConnected())
							? FSlateColor(MenuDarkText)
							: FSlateColor(MenuTextMuted);
					})
					.Text(FText::FromString(TEXT("RESUME FLIGHT")))
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				[
					MenuMakeKeyCap(TEXT("ESC"), true)
				]
			]
		];

	return SNew(SBox)
		.Padding(FMargin(28.0f, 14.0f))
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			[
				SNew(SBox)
				.MinDesiredWidth(104.0f)
				[
					MenuWrapFocusableButton(QuitBtn, []() { return MenuFrameBorder; })
				]
			]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(14.0f, 0.0f, 0.0f, 0.0f)
			[
				SNew(STextBlock)
				.Font(FCoreStyle::GetDefaultFontStyle("Regular", 9))
				.ColorAndOpacity(MenuTextMuted)
				.Text(FText::FromString(MenuGetBuildVersionLabel()))
			]
			+ SHorizontalBox::Slot()
			.FillWidth(1.0f)
			[
				SNew(SSpacer)
			]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			[
				MenuWrapFocusableButton(ResumeBtn, [WeakPawn = OwnerPawn]()
				{
					const ASpaceArenaPawn* P = WeakPawn.Get();
					const UPopgunClientComponent* C = P ? P->GetPopgunClient() : nullptr;
					return (C && C->IsConnected()) ? MenuAccentTealBright : MenuFrameBorder;
				})
			]
		];
}

TSharedRef<SWidget> SSpaceArenaMenu::BuildSessionTab()
{
	TSharedRef<SButton> ConnectBtn = SNew(SButton)
		.ButtonStyle(&MenuGetFlatButtonStyle())
		.ContentPadding(FMargin(0.0f))
		.OnClicked(this, &SSpaceArenaMenu::HandleConnectOrDisconnect)
		[
			SNew(SBorder)
			.BorderImage(MenuGetWhiteBrush())
			.HAlign(HAlign_Center)
			.VAlign(VAlign_Center)
			.Padding(FMargin(18.0f, 8.0f))
			.BorderBackgroundColor_Lambda([WeakPawn = OwnerPawn]()
			{
				const ASpaceArenaPawn* P = WeakPawn.Get();
				const UPopgunClientComponent* C = P ? P->GetPopgunClient() : nullptr;
				return (C && (C->IsConnected() || C->IsConnecting()))
					? FSlateColor(MenuDangerBtnBg)
					: FSlateColor(MenuActiveBtnBg);
			})
			[
				SNew(STextBlock)
				.Font(FCoreStyle::GetDefaultFontStyle("Bold", 10))
				.ColorAndOpacity(MenuTextPrimary)
				.Text_Lambda([WeakPawn = OwnerPawn]()
				{
					const ASpaceArenaPawn* P = WeakPawn.Get();
					const UPopgunClientComponent* C = P ? P->GetPopgunClient() : nullptr;
					if (C && (C->IsConnected() || C->IsConnecting()))
					{
						return FText::FromString(TEXT("DISCONNECT"));
					}
					return FText::FromString(TEXT("CONNECT"));
				})
			]
		];

	return SNew(SVerticalBox)

		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(0.0f, 0.0f, 0.0f, 10.0f)
		[
			MakeSectionHeader(TEXT("PILOT"), MenuAccentTeal)
		]

		// Pilot Name
		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(0.0f, 4.0f)
		[
			MakeLabeledRow(
				TEXT("Pilot Name"),
				SNew(SBorder)
				.BorderImage(MenuGetWhiteBrush())
				.BorderBackgroundColor(MenuFrameBorder)
				.Padding(FMargin(1.0f))
				[
					SAssignNew(PlayerNameBox, SEditableTextBox)
					.Font(FCoreStyle::GetDefaultFontStyle("Regular", 11))
					.ForegroundColor(MenuTextPrimary)
					.BackgroundColor(MenuInputBg)
					.HintText(FText::FromString(TEXT("e.g. Maverick")))
					.OnTextChanged_Lambda([WeakPawn = OwnerPawn](const FText& NewText)
					{
						if (ASpaceArenaPawn* P = WeakPawn.Get())
						{
							const FString Trimmed = NewText.ToString().Left(24);
							P->SetPilotName(Trimmed);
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
			)
		]

		// Ship Class cards
		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(0.0f, 10.0f, 0.0f, 18.0f)
		[
			MakeLabeledRow(
				TEXT("Ship Class"),
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().FillWidth(1.0f).Padding(0.0f, 0.0f, 8.0f, 0.0f)
				[
					MakeShipClassCard(0, TEXT("VIPER"))
				]
				+ SHorizontalBox::Slot().FillWidth(1.0f).Padding(0.0f, 0.0f, 8.0f, 0.0f)
				[
					MakeShipClassCard(1, TEXT("NOVA"))
				]
				+ SHorizontalBox::Slot().FillWidth(1.0f).Padding(0.0f, 0.0f, 8.0f, 0.0f)
				[
					MakeShipClassCard(2, TEXT("WRAITH"))
				]
				+ SHorizontalBox::Slot().FillWidth(1.0f)
				[
					MakeShipClassCard(3, TEXT("BASTION"))
				]
			)
		]

		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(0.0f, 4.0f, 0.0f, 10.0f)
		[
			MakeSectionHeader(TEXT("CONNECTION"), MenuAccentTeal)
		]

		// Server Address + Connect/Disconnect
		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(0.0f, 4.0f)
		[
			MakeLabeledRow(
				TEXT("Server Address"),
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot()
				.FillWidth(1.0f)
				.Padding(0.0f, 0.0f, 10.0f, 0.0f)
				[
					SNew(SBorder)
					.BorderImage(MenuGetWhiteBrush())
					.BorderBackgroundColor(MenuFrameBorder)
					.Padding(FMargin(1.0f))
					[
						SAssignNew(ServerAddressBox, SEditableTextBox)
						.Font(FCoreStyle::GetDefaultFontStyle("Regular", 11))
						.ForegroundColor(MenuTextPrimary)
						.BackgroundColor(MenuInputBg)
						.HintText(FText::FromString(TEXT("127.0.0.1:7777")))
						.OnTextCommitted_Lambda([this](const FText&, ETextCommit::Type CommitType)
						{
							if (CommitType == ETextCommit::OnEnter)
							{
								HandleConnectOrDisconnect();
							}
						})
					]
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				[
					SNew(SBox)
					.MinDesiredWidth(132.0f)
					[
						MenuWrapFocusableButton(ConnectBtn, [WeakPawn = OwnerPawn]()
						{
							const ASpaceArenaPawn* P = WeakPawn.Get();
							const UPopgunClientComponent* C = P ? P->GetPopgunClient() : nullptr;
							return (C && (C->IsConnected() || C->IsConnecting()))
								? MenuDangerBorder
								: MenuAccentTeal;
						})
					]
				]
			)
		]

		// Live connection status directly under the server field
		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(0.0f, 6.0f, 0.0f, 4.0f)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.AutoWidth()
			[
				SNew(SBox)
				.WidthOverride(MenuLabelColumnWidth)
			]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(0.0f, 0.0f, 8.0f, 0.0f)
			[
				SNew(SBox)
				.WidthOverride(7.0f)
				.HeightOverride(7.0f)
				[
					SNew(SBorder)
					.BorderImage(MenuGetWhiteBrush())
					.BorderBackgroundColor_Lambda([WeakPawn = OwnerPawn]()
					{
						const ASpaceArenaPawn* P = WeakPawn.Get();
						const UPopgunClientComponent* C = P ? P->GetPopgunClient() : nullptr;
						return FSlateColor(MenuResolveConnectionColor(C));
					})
				]
			]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			[
				SNew(STextBlock)
				.Font(FCoreStyle::GetDefaultFontStyle("Bold", 10))
				.ColorAndOpacity_Lambda([WeakPawn = OwnerPawn]()
				{
					const ASpaceArenaPawn* P = WeakPawn.Get();
					const UPopgunClientComponent* C = P ? P->GetPopgunClient() : nullptr;
					return FSlateColor(MenuResolveConnectionColor(C));
				})
				.Text_Lambda([WeakPawn = OwnerPawn]()
				{
					const ASpaceArenaPawn* P = WeakPawn.Get();
					const UPopgunClientComponent* C = P ? P->GetPopgunClient() : nullptr;
					return C
						? FText::FromString(C->GetStatusText())
						: FText::FromString(TEXT("disconnected"));
				})
			]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(10.0f, 0.0f)
			[
				SNew(STextBlock)
				.Font(FCoreStyle::GetDefaultFontStyle("Regular", 10))
				.ColorAndOpacity(MenuTextMuted)
				.Text(FText::FromString(TEXT("|")))
			]
			+ SHorizontalBox::Slot()
			.FillWidth(1.0f)
			.VAlign(VAlign_Center)
			[
				SNew(STextBlock)
				.Font(FCoreStyle::GetDefaultFontStyle("Regular", 10))
				.ColorAndOpacity(MenuTextLabel)
				.Text_Lambda([WeakPawn = OwnerPawn]()
				{
					const ASpaceArenaPawn* P = WeakPawn.Get();
					return FText::FromString(FString::Printf(
						TEXT("Server: %s"),
						P ? *P->GetServerAddress() : TEXT("-")
					));
				})
			]
		];
}

TSharedRef<SWidget> SSpaceArenaMenu::BuildControlsTab()
{
	return SNew(SVerticalBox)

		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(0.0f, 0.0f, 0.0f, 10.0f)
		[
			MakeSectionHeader(TEXT("FLIGHT CONTROLS"), MenuAccentTeal)
		]

		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(0.0f, 6.0f)
		[
			MakeLabeledRow(
				TEXT("Sensitivity"),
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot()
				.FillWidth(1.0f)
				.VAlign(VAlign_Center)
				.Padding(0.0f, 0.0f, 12.0f, 0.0f)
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
					.WidthOverride(52.0f)
					[
						SNew(STextBlock)
						.Justification(ETextJustify::Right)
						.Font(FCoreStyle::GetDefaultFontStyle("Bold", 10))
						.ColorAndOpacity(MenuTextPrimary)
						.Text_Lambda([this]()
						{
							return FText::FromString(FString::Printf(TEXT("%.2fx"), PendingSensitivityValue));
						})
					]
				]
			)
		]

		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(0.0f, 6.0f)
		[
			MakeLabeledRow(
				TEXT("Mouse Y-Axis"),
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().FillWidth(1.0f).Padding(0.0f, 0.0f, 8.0f, 0.0f)
				[
					MakeChoiceButton(TEXT("Normal"), [WeakPawn = OwnerPawn]()
					{
						const ASpaceArenaPawn* P = WeakPawn.Get();
						return P && !P->IsMouseYInverted();
					}, FOnClicked::CreateLambda([WeakPawn = OwnerPawn]()
					{
						if (ASpaceArenaPawn* P = WeakPawn.Get())
						{
							P->SetInvertMouseY(false, true);
						}
						return FReply::Handled();
					}))
				]
				+ SHorizontalBox::Slot().FillWidth(1.0f)
				[
					MakeChoiceButton(TEXT("Inverted (I)"), [WeakPawn = OwnerPawn]()
					{
						const ASpaceArenaPawn* P = WeakPawn.Get();
						return P && P->IsMouseYInverted();
					}, FOnClicked::CreateLambda([WeakPawn = OwnerPawn]()
					{
						if (ASpaceArenaPawn* P = WeakPawn.Get())
						{
							P->SetInvertMouseY(true, true);
						}
						return FReply::Handled();
					}))
				]
			)
		]

		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(0.0f, 6.0f)
		[
			MakeLabeledRow(
				TEXT("Mouse X-Axis"),
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().FillWidth(1.0f).Padding(0.0f, 0.0f, 8.0f, 0.0f)
				[
					MakeChoiceButton(TEXT("Normal"), [WeakPawn = OwnerPawn]()
					{
						const ASpaceArenaPawn* P = WeakPawn.Get();
						return P && !P->IsMouseXInverted();
					}, FOnClicked::CreateLambda([WeakPawn = OwnerPawn]()
					{
						if (ASpaceArenaPawn* P = WeakPawn.Get())
						{
							P->SetInvertMouseX(false, true);
						}
						return FReply::Handled();
					}))
				]
				+ SHorizontalBox::Slot().FillWidth(1.0f)
				[
					MakeChoiceButton(TEXT("Inverted"), [WeakPawn = OwnerPawn]()
					{
						const ASpaceArenaPawn* P = WeakPawn.Get();
						return P && P->IsMouseXInverted();
					}, FOnClicked::CreateLambda([WeakPawn = OwnerPawn]()
					{
						if (ASpaceArenaPawn* P = WeakPawn.Get())
						{
							P->SetInvertMouseX(true, true);
						}
						return FReply::Handled();
					}))
				]
			)
		];
}

TSharedRef<SWidget> SSpaceArenaMenu::BuildDisplayTab()
{
	return SNew(SVerticalBox)

		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(0.0f, 0.0f, 0.0f, 10.0f)
		[
			MakeSectionHeader(TEXT("VIDEO & OVERLAYS"), MenuAccentTeal)
		]

		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(0.0f, 6.0f)
		[
			MakeLabeledRow(
				TEXT("Window Mode"),
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().FillWidth(1.0f).Padding(0.0f, 0.0f, 8.0f, 0.0f)
				[
					MakeChoiceButton(TEXT("Windowed"), []()
					{
						const UGameUserSettings* S = UGameUserSettings::GetGameUserSettings();
						return S && S->GetFullscreenMode() == EWindowMode::Windowed;
					}, FOnClicked::CreateSP(this, &SSpaceArenaMenu::SelectWindowMode, 0))
				]
				+ SHorizontalBox::Slot().FillWidth(1.0f).Padding(0.0f, 0.0f, 8.0f, 0.0f)
				[
					MakeChoiceButton(TEXT("Borderless"), []()
					{
						const UGameUserSettings* S = UGameUserSettings::GetGameUserSettings();
						return S && S->GetFullscreenMode() == EWindowMode::WindowedFullscreen;
					}, FOnClicked::CreateSP(this, &SSpaceArenaMenu::SelectWindowMode, 1))
				]
				+ SHorizontalBox::Slot().FillWidth(1.0f)
				[
					MakeChoiceButton(TEXT("Fullscreen"), []()
					{
						const UGameUserSettings* S = UGameUserSettings::GetGameUserSettings();
						return S && S->GetFullscreenMode() == EWindowMode::Fullscreen;
					}, FOnClicked::CreateSP(this, &SSpaceArenaMenu::SelectWindowMode, 2))
				]
			)
		]

		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(0.0f, 6.0f)
		[
			MakeLabeledRow(
				TEXT("Resolution"),
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().FillWidth(1.0f).Padding(0.0f, 0.0f, 8.0f, 0.0f)
				[
					MakeChoiceButton(TEXT("720p"), []()
					{
						const UGameUserSettings* S = UGameUserSettings::GetGameUserSettings();
						return S && S->GetScreenResolution() == FIntPoint(1280, 720);
					}, FOnClicked::CreateSP(this, &SSpaceArenaMenu::SelectResolution, 1280, 720))
				]
				+ SHorizontalBox::Slot().FillWidth(1.0f).Padding(0.0f, 0.0f, 8.0f, 0.0f)
				[
					MakeChoiceButton(TEXT("900p"), []()
					{
						const UGameUserSettings* S = UGameUserSettings::GetGameUserSettings();
						return S && S->GetScreenResolution() == FIntPoint(1600, 900);
					}, FOnClicked::CreateSP(this, &SSpaceArenaMenu::SelectResolution, 1600, 900))
				]
				+ SHorizontalBox::Slot().FillWidth(1.0f).Padding(0.0f, 0.0f, 8.0f, 0.0f)
				[
					MakeChoiceButton(TEXT("1080p"), []()
					{
						const UGameUserSettings* S = UGameUserSettings::GetGameUserSettings();
						return S && S->GetScreenResolution() == FIntPoint(1920, 1080);
					}, FOnClicked::CreateSP(this, &SSpaceArenaMenu::SelectResolution, 1920, 1080))
				]
				+ SHorizontalBox::Slot().FillWidth(1.0f)
				[
					MakeChoiceButton(TEXT("1440p"), []()
					{
						const UGameUserSettings* S = UGameUserSettings::GetGameUserSettings();
						return S && S->GetScreenResolution() == FIntPoint(2560, 1440);
					}, FOnClicked::CreateSP(this, &SSpaceArenaMenu::SelectResolution, 2560, 1440))
				]
			)
		]

		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(0.0f, 10.0f)
		[
			MakeLabeledRow(
				TEXT("Options"),
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot()
				.FillWidth(1.0f)
				.VAlign(VAlign_Center)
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
						.Font(FCoreStyle::GetDefaultFontStyle("Regular", 10))
						.Text(FText::FromString(TEXT("V-Sync")))
						.ColorAndOpacity(MenuTextPrimary)
					]
				]
				+ SHorizontalBox::Slot()
				.FillWidth(1.0f)
				.VAlign(VAlign_Center)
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
						.Font(FCoreStyle::GetDefaultFontStyle("Regular", 10))
						.Text(FText::FromString(TEXT("Telemetry (F3)")))
						.ColorAndOpacity(MenuTextPrimary)
					]
				]
			)
		];
}

TSharedRef<SWidget> SSpaceArenaMenu::BuildAudioTab()
{
	TSharedRef<SButton> PrevBtn = SNew(SButton)
		.ButtonStyle(&MenuGetFlatButtonStyle())
		.ContentPadding(FMargin(0.0f))
		.OnClicked(this, &SSpaceArenaMenu::HandlePrevTrack)
		[
			SNew(SBorder)
			.BorderImage(MenuGetWhiteBrush())
			.BorderBackgroundColor(MenuIdleBtnBg)
			.Padding(FMargin(12.0f, 6.0f))
			[
				SNew(STextBlock)
				.Font(FCoreStyle::GetDefaultFontStyle("Bold", 10))
				.Text(FText::FromString(TEXT("<")))
				.ColorAndOpacity(MenuTextPrimary)
			]
		];

	TSharedRef<SButton> NextBtn = SNew(SButton)
		.ButtonStyle(&MenuGetFlatButtonStyle())
		.ContentPadding(FMargin(0.0f))
		.OnClicked(this, &SSpaceArenaMenu::HandleNextTrack)
		[
			SNew(SBorder)
			.BorderImage(MenuGetWhiteBrush())
			.BorderBackgroundColor(MenuIdleBtnBg)
			.Padding(FMargin(12.0f, 6.0f))
			[
				SNew(STextBlock)
				.Font(FCoreStyle::GetDefaultFontStyle("Bold", 10))
				.Text(FText::FromString(TEXT(">")))
				.ColorAndOpacity(MenuTextPrimary)
			]
		];

	TSharedRef<SButton> MuteBtn = SNew(SButton)
		.ButtonStyle(&MenuGetFlatButtonStyle())
		.ContentPadding(FMargin(0.0f))
		.OnClicked(this, &SSpaceArenaMenu::HandleToggleMusicMute)
		[
			SNew(SBorder)
			.BorderImage(MenuGetWhiteBrush())
			.Padding(FMargin(14.0f, 6.0f))
			.BorderBackgroundColor_Lambda([WeakPawn = OwnerPawn]()
			{
				const ASpaceArenaPawn* P = WeakPawn.Get();
				const USpaceArenaAudioSubsystem* Audio = P ? USpaceArenaAudioSubsystem::Get(P->GetWorld()) : nullptr;
				return (Audio && !Audio->IsMusicMuted())
					? FSlateColor(MenuActiveBtnBg)
					: FSlateColor(MenuIdleBtnBg);
			})
			[
				SNew(STextBlock)
				.Font(FCoreStyle::GetDefaultFontStyle("Bold", 9))
				.ColorAndOpacity(MenuTextPrimary)
				.Text_Lambda([WeakPawn = OwnerPawn]()
				{
					const ASpaceArenaPawn* P = WeakPawn.Get();
					const USpaceArenaAudioSubsystem* Audio = P ? USpaceArenaAudioSubsystem::Get(P->GetWorld()) : nullptr;
					return (Audio && Audio->IsMusicMuted())
						? FText::FromString(TEXT("MUTED"))
						: FText::FromString(TEXT("MUSIC ON"));
				})
			]
		];

	return SNew(SVerticalBox)

		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(0.0f, 0.0f, 0.0f, 10.0f)
		[
			MakeSectionHeader(TEXT("SOUNDTRACK & MIX"), MenuAccentTeal)
		]

		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(0.0f, 6.0f)
		[
			MakeLabeledRow(
				TEXT("Soundtrack"),
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.Padding(0.0f, 0.0f, 6.0f, 0.0f)
				[
					MenuWrapFocusableButton(PrevBtn, []() { return MenuFrameBorder; })
				]
				+ SHorizontalBox::Slot()
				.FillWidth(1.0f)
				.VAlign(VAlign_Center)
				.Padding(8.0f, 0.0f)
				[
					SNew(STextBlock)
					.Justification(ETextJustify::Center)
					.Font(FCoreStyle::GetDefaultFontStyle("Bold", 10))
					.ColorAndOpacity(MenuTextPrimary)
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
				.Padding(6.0f, 0.0f, 10.0f, 0.0f)
				[
					MenuWrapFocusableButton(NextBtn, []() { return MenuFrameBorder; })
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				[
					MenuWrapFocusableButton(MuteBtn, [WeakPawn = OwnerPawn]()
					{
						const ASpaceArenaPawn* P = WeakPawn.Get();
						const USpaceArenaAudioSubsystem* Audio = P ? USpaceArenaAudioSubsystem::Get(P->GetWorld()) : nullptr;
						return (Audio && !Audio->IsMusicMuted()) ? MenuAccentTeal : MenuFrameBorder;
					})
				]
			)
		]

		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(0.0f, 6.0f)
		[
			MakeLabeledRow(
				TEXT("Music Volume"),
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot()
				.FillWidth(1.0f)
				.VAlign(VAlign_Center)
				.Padding(0.0f, 0.0f, 12.0f, 0.0f)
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
					.WidthOverride(44.0f)
					[
						SNew(STextBlock)
						.Justification(ETextJustify::Right)
						.Font(FCoreStyle::GetDefaultFontStyle("Bold", 10))
						.ColorAndOpacity(MenuTextPrimary)
						.Text_Lambda([WeakPawn = OwnerPawn]()
						{
							const ASpaceArenaPawn* P = WeakPawn.Get();
							const USpaceArenaAudioSubsystem* Audio = P ? USpaceArenaAudioSubsystem::Get(P->GetWorld()) : nullptr;
							const int32 Pct = FMath::RoundToInt((Audio ? Audio->GetMusicVolume() : 0.7f) * 100.0f);
							return FText::FromString(FString::Printf(TEXT("%d%%"), Pct));
						})
					]
				]
			)
		]

		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(0.0f, 6.0f)
		[
			MakeLabeledRow(
				TEXT("SFX Volume"),
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot()
				.FillWidth(1.0f)
				.VAlign(VAlign_Center)
				.Padding(0.0f, 0.0f, 12.0f, 0.0f)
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
					.WidthOverride(44.0f)
					[
						SNew(STextBlock)
						.Justification(ETextJustify::Right)
						.Font(FCoreStyle::GetDefaultFontStyle("Bold", 10))
						.ColorAndOpacity(MenuTextPrimary)
						.Text_Lambda([WeakPawn = OwnerPawn]()
						{
							const ASpaceArenaPawn* P = WeakPawn.Get();
							const USpaceArenaAudioSubsystem* Audio = P ? USpaceArenaAudioSubsystem::Get(P->GetWorld()) : nullptr;
							const int32 Pct = FMath::RoundToInt((Audio ? Audio->GetSfxVolume() : 0.85f) * 100.0f);
							return FText::FromString(FString::Printf(TEXT("%d%%"), Pct));
						})
					]
				]
			)
		];
}

TSharedRef<SWidget> SSpaceArenaMenu::BuildBotsTab()
{
	return SNew(SVerticalBox)

		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(0.0f, 0.0f, 0.0f, 10.0f)
		[
			MakeSectionHeader(TEXT("BOTS (STRESS TEST)"), MenuAccentPink)
		]

		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(0.0f, 6.0f)
		[
			MakeLabeledRow(
				TEXT("AI Bots"),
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
					.Font(FCoreStyle::GetDefaultFontStyle("Regular", 10))
					.Text(FText::FromString(TEXT("Enable AI Bots")))
					.ColorAndOpacity(MenuTextPrimary)
				]
			)
		]

		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(0.0f, 6.0f)
		[
			MakeLabeledRow(
				TEXT("Bot Count"),
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot()
				.FillWidth(1.0f)
				.VAlign(VAlign_Center)
				.Padding(0.0f, 0.0f, 12.0f, 0.0f)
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
					.WidthOverride(36.0f)
					[
						SNew(STextBlock)
						.Justification(ETextJustify::Right)
						.Font(FCoreStyle::GetDefaultFontStyle("Bold", 10))
						.ColorAndOpacity(MenuTextPrimary)
						.Text_Lambda([this]()
						{
							return FText::AsNumber(FMath::RoundToInt(PendingBotSliderValue));
						})
					]
				]
			)
		]

		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(0.0f, 6.0f)
		[
			MakeLabeledRow(
				TEXT("Difficulty"),
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().FillWidth(1.0f).Padding(0.0f, 0.0f, 8.0f, 0.0f)
				[
					MakeChoiceButton(TEXT("Easy"), [WeakPawn = OwnerPawn]()
					{
						const ASpaceArenaPawn* P = WeakPawn.Get();
						return P && P->GetBotDifficulty() == 0;
					}, FOnClicked::CreateSP(this, &SSpaceArenaMenu::SelectBotDifficulty, 0))
				]
				+ SHorizontalBox::Slot().FillWidth(1.0f).Padding(0.0f, 0.0f, 8.0f, 0.0f)
				[
					MakeChoiceButton(TEXT("Normal"), [WeakPawn = OwnerPawn]()
					{
						const ASpaceArenaPawn* P = WeakPawn.Get();
						return P && P->GetBotDifficulty() == 1;
					}, FOnClicked::CreateSP(this, &SSpaceArenaMenu::SelectBotDifficulty, 1))
				]
				+ SHorizontalBox::Slot().FillWidth(1.0f)
				[
					MakeChoiceButton(TEXT("Hard"), [WeakPawn = OwnerPawn]()
					{
						const ASpaceArenaPawn* P = WeakPawn.Get();
						return P && P->GetBotDifficulty() == 2;
					}, FOnClicked::CreateSP(this, &SSpaceArenaMenu::SelectBotDifficulty, 2))
				]
			)
		];
}

TSharedRef<SWidget> SSpaceArenaMenu::BuildKeybindsTab()
{
	BuiltKeybindRowCount = 0;

	static constexpr SpaceArenaKeybinds::ECategory Categories[] = {
		SpaceArenaKeybinds::ECategory::Flight,
		SpaceArenaKeybinds::ECategory::WeaponsTargeting,
		SpaceArenaKeybinds::ECategory::ShieldsOther,
	};

	TSharedRef<SHorizontalBox> Columns = SNew(SHorizontalBox);
	for (int32 CatIdx = 0; CatIdx < static_cast<int32>(UE_ARRAY_COUNT(Categories)); ++CatIdx)
	{
		const SpaceArenaKeybinds::ECategory Category = Categories[CatIdx];
		TSharedRef<SVerticalBox> ColBox = SNew(SVerticalBox)
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0.0f, 0.0f, 0.0f, 8.0f)
			[
				MakeSectionHeader(SpaceArenaKeybinds::CategoryTitle(Category), MenuAccentTeal)
			];

		for (int32 BindIdx = 0; BindIdx < static_cast<int32>(UE_ARRAY_COUNT(SpaceArenaKeybinds::Bindings)); ++BindIdx)
		{
			const SpaceArenaKeybinds::FBinding& Entry = SpaceArenaKeybinds::Bindings[BindIdx];
			if (Entry.Category != Category)
			{
				continue;
			}
			++BuiltKeybindRowCount;

			ColBox->AddSlot()
				.AutoHeight()
				.Padding(0.0f, 2.0f)
				[
					SNew(SVerticalBox)
					+ SVerticalBox::Slot()
					.AutoHeight()
					.Padding(0.0f, 4.0f)
					[
						SNew(SHorizontalBox)
						+ SHorizontalBox::Slot()
						.FillWidth(1.0f)
						.VAlign(VAlign_Center)
						.Padding(0.0f, 0.0f, 8.0f, 0.0f)
						[
							SNew(STextBlock)
							.Font(FCoreStyle::GetDefaultFontStyle("Regular", 9))
							.ColorAndOpacity(MenuTextPrimary)
							.AutoWrapText(true)
							.Text(FText::FromString(Entry.Action))
						]
						+ SHorizontalBox::Slot()
						.AutoWidth()
						.VAlign(VAlign_Center)
						[
							MenuMakeKeyCombo(Entry.Keys)
						]
					]
					+ SVerticalBox::Slot()
					.AutoHeight()
					[
						MenuMakeDivider()
					]
				];
		}

		const float RightPad = (CatIdx + 1 < static_cast<int32>(UE_ARRAY_COUNT(Categories))) ? 18.0f : 0.0f;
		Columns->AddSlot()
			.FillWidth(1.0f)
			.Padding(0.0f, 0.0f, RightPad, 0.0f)
			[
				ColBox
			];
	}

	return SNew(SVerticalBox)
		+ SVerticalBox::Slot()
		.AutoHeight()
		[
			Columns
		]
		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(0.0f, 14.0f, 0.0f, 0.0f)
		[
			SNew(STextBlock)
			.Font(FCoreStyle::GetDefaultFontStyle("Bold", 9))
			.ColorAndOpacity(MenuTextMuted)
			.Text(FText::FromString(TEXT("READ-ONLY REFERENCE")))
		];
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
	if (Key == EKeys::F1)
	{
		return SelectTab(ESpaceArenaMenuTab::Keybinds);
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

FReply SSpaceArenaMenu::SelectTab(ESpaceArenaMenuTab Tab)
{
	ActiveTab = Tab;
	if (TabScrollBox.IsValid())
	{
		TabScrollBox->ScrollToStart();
	}
	return FReply::Handled();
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
	return SNew(SHorizontalBox)
		+ SHorizontalBox::Slot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		.Padding(0.0f, 0.0f, 10.0f, 0.0f)
		[
			SNew(STextBlock)
			.Text(FText::FromString(Title))
			.ColorAndOpacity(Color)
			.Font(FCoreStyle::GetDefaultFontStyle("Bold", 9))
		]
		+ SHorizontalBox::Slot()
		.FillWidth(1.0f)
		.VAlign(VAlign_Center)
		[
			MenuMakeDivider()
		];
}

TSharedRef<SWidget> SSpaceArenaMenu::MakeLabeledRow(const FString& Label, TSharedRef<SWidget> Content) const
{
	return SNew(SHorizontalBox)
		+ SHorizontalBox::Slot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		[
			SNew(SBox)
			.WidthOverride(MenuLabelColumnWidth)
			[
				SNew(STextBlock)
				.Font(FCoreStyle::GetDefaultFontStyle("Regular", 10))
				.Text(FText::FromString(Label))
				.ColorAndOpacity(MenuTextLabel)
			]
		]
		+ SHorizontalBox::Slot()
		.FillWidth(1.0f)
		.VAlign(VAlign_Center)
		[
			Content
		];
}

TSharedRef<SWidget> SSpaceArenaMenu::MakeChoiceButton(
	const FString& Label,
	TFunction<bool()> IsSelected,
	FOnClicked OnClicked
) const
{
	// Shared predicate so border, fill, and text stay in sync without duplicating captures.
	TSharedRef<TFunction<bool()>> SharedSel = MakeShared<TFunction<bool()>>(MoveTemp(IsSelected));

	TSharedRef<SButton> Btn = SNew(SButton)
		.ButtonStyle(&MenuGetFlatButtonStyle())
		.ContentPadding(FMargin(0.0f))
		.OnClicked(OnClicked)
		[
			SNew(SBorder)
			.BorderImage(MenuGetWhiteBrush())
			.HAlign(HAlign_Center)
			.VAlign(VAlign_Center)
			.Padding(FMargin(10.0f, 7.0f))
			.BorderBackgroundColor_Lambda([SharedSel]()
			{
				return (*SharedSel)() ? FSlateColor(MenuActiveBtnBg) : FSlateColor(MenuIdleBtnBg);
			})
			[
				SNew(STextBlock)
				.Font(FCoreStyle::GetDefaultFontStyle("Bold", 9))
				.ColorAndOpacity_Lambda([SharedSel]()
				{
					return (*SharedSel)() ? FSlateColor(MenuAccentTealBright) : FSlateColor(MenuTextPrimary);
				})
				.Text(FText::FromString(Label))
			]
		];

	return MenuWrapFocusableButton(Btn, [SharedSel]()
	{
		return (*SharedSel)() ? MenuAccentTealBright : MenuFrameBorder;
	});
}

TSharedRef<SWidget> SSpaceArenaMenu::MakeShipClassCard(int32 ClassIndex, const FString& Label)
{
	TSharedRef<SButton> Btn = SNew(SButton)
		.ButtonStyle(&MenuGetFlatButtonStyle())
		.ContentPadding(FMargin(0.0f))
		.OnClicked(this, &SSpaceArenaMenu::SelectShipClass, ClassIndex)
		[
			SNew(SOverlay)
			+ SOverlay::Slot()
			[
				SNew(SBorder)
				.BorderImage(MenuGetWhiteBrush())
				.Padding(FMargin(12.0f, 10.0f))
				.BorderBackgroundColor_Lambda([WeakPawn = OwnerPawn, ClassIndex]()
				{
					const ASpaceArenaPawn* P = WeakPawn.Get();
					return (P && P->GetShipClass() == ClassIndex)
						? FSlateColor(MenuCardSelectedBg)
						: FSlateColor(MenuCardBg);
				})
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot()
					.AutoWidth()
					.VAlign(VAlign_Center)
					.Padding(0.0f, 0.0f, 10.0f, 0.0f)
					[
						MenuBuildShipSilhouette(ClassIndex, OwnerPawn)
					]
					+ SHorizontalBox::Slot()
					.FillWidth(1.0f)
					.VAlign(VAlign_Center)
					[
						SNew(STextBlock)
						.Font(FCoreStyle::GetDefaultFontStyle("Bold", 10))
						.Text(FText::FromString(Label))
						.ColorAndOpacity_Lambda([WeakPawn = OwnerPawn, ClassIndex]()
						{
							const ASpaceArenaPawn* P = WeakPawn.Get();
							return (P && P->GetShipClass() == ClassIndex)
								? FSlateColor(MenuAccentTealBright)
								: FSlateColor(MenuTextPrimary);
						})
					]
				]
			]
			// Active selection pip in top-right corner
			+ SOverlay::Slot()
			.HAlign(HAlign_Right)
			.VAlign(VAlign_Top)
			.Padding(FMargin(0.0f, 6.0f, 6.0f, 0.0f))
			[
				SNew(SBox)
				.WidthOverride(6.0f)
				.HeightOverride(6.0f)
				.Visibility_Lambda([WeakPawn = OwnerPawn, ClassIndex]()
				{
					const ASpaceArenaPawn* P = WeakPawn.Get();
					return (P && P->GetShipClass() == ClassIndex)
						? EVisibility::Visible
						: EVisibility::Collapsed;
				})
				[
					SNew(SBorder)
					.BorderImage(MenuGetWhiteBrush())
					.BorderBackgroundColor(MenuAccentTealBright)
				]
			]
		];

	return MenuWrapFocusableButton(Btn, [WeakPawn = OwnerPawn, ClassIndex]()
	{
		const ASpaceArenaPawn* P = WeakPawn.Get();
		return (P && P->GetShipClass() == ClassIndex) ? MenuAccentTealBright : MenuFrameBorder;
	});
}

#if WITH_DEV_AUTOMATION_TESTS
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSpaceArenaMenuKeybindsTest,
	"SpaceArena.UI.MenuKeybindsTableAndF1Tab",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSpaceArenaMenuKeybindsTest::RunTest(const FString& Parameters)
{
	int32 CategorizedCount = 0;
	for (int32 Idx = 0; Idx < static_cast<int32>(UE_ARRAY_COUNT(SpaceArenaKeybinds::Bindings)); ++Idx)
	{
		const SpaceArenaKeybinds::FBinding& Entry = SpaceArenaKeybinds::Bindings[Idx];
		TestTrue(TEXT("Keybind has non-empty key label"), Entry.Keys != nullptr && Entry.Keys[0] != TEXT('\0'));
		TestTrue(TEXT("Keybind has non-empty action label"), Entry.Action != nullptr && Entry.Action[0] != TEXT('\0'));
		const TCHAR* CatTitle = SpaceArenaKeybinds::CategoryTitle(Entry.Category);
		TestTrue(TEXT("Keybind category has title"), CatTitle != nullptr && CatTitle[0] != TEXT('\0'));
		++CategorizedCount;
	}
	TestEqual(TEXT("All bindings accounted for"), CategorizedCount, static_cast<int32>(UE_ARRAY_COUNT(SpaceArenaKeybinds::Bindings)));

	if (FSlateApplication::IsInitialized())
	{
		TSharedRef<SSpaceArenaMenu> Menu = SNew(SSpaceArenaMenu);
		TestEqual(
			TEXT("Keybinds tab built one row per binding"),
			Menu->GetBuiltKeybindRowCount(),
			static_cast<int32>(UE_ARRAY_COUNT(SpaceArenaKeybinds::Bindings))
		);
		TestEqual(TEXT("Default active tab is Session"), Menu->GetActiveTab(), ESpaceArenaMenuTab::Session);

		const FKeyEvent F1Event(EKeys::F1, FModifierKeysState(), 0, false, 0, 0);
		const FReply Reply = Menu->OnKeyDown(FGeometry(), F1Event);
		TestTrue(TEXT("F1 handled locally by menu"), Reply.IsEventHandled());
		TestEqual(TEXT("F1 switches menu to Keybinds tab"), Menu->GetActiveTab(), ESpaceArenaMenuTab::Keybinds);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSpaceArenaMenuVersionLabelTest,
	"SpaceArena.UI.MenuVersionLabelFormat",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSpaceArenaMenuVersionLabelTest::RunTest(const FString& Parameters)
{
	TestEqual(TEXT("Bare semver gets v prefix"), MenuFormatBuildVersion(TEXT("0.28.1")), TEXT("v0.28.1"));
	TestEqual(TEXT("Whitespace and uppercase V normalized"), MenuFormatBuildVersion(TEXT("  V0.28.1  ")), TEXT("v0.28.1"));
	TestEqual(TEXT("Lowercase v preserved"), MenuFormatBuildVersion(TEXT("v0.28.1")), TEXT("v0.28.1"));
	TestTrue(TEXT("Empty rejected"), MenuFormatBuildVersion(TEXT("  ")).IsEmpty());
	TestTrue(TEXT("Default 1.0 rejected"), MenuFormatBuildVersion(TEXT("1.0")).IsEmpty());
	TestTrue(TEXT("Default 1.0.0.0 rejected"), MenuFormatBuildVersion(TEXT("1.0.0.0")).IsEmpty());
	TestEqual(TEXT("Editor dev fallback"), MenuGetBuildVersionLabel(), TEXT("dev"));
	return true;
}
#endif
