#include "MobaArenaMenu.h"

#include "Engine/Texture2D.h"
#include "InputCoreTypes.h"
#include "MobaArenaArt.h"
#include "Rendering/DrawElements.h"
#include "Styling/CoreStyle.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SScaleBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SOverlay.h"
#include "Widgets/Text/STextBlock.h"

namespace
{
	FLinearColor SrgbHex(const TCHAR* Hex, float Alpha = 1.0f)
	{
		FLinearColor Color = FLinearColor::FromSRGBColor(FColor::FromHex(Hex));
		Color.A = Alpha;
		return Color;
	}

	// Arcane Fantasy palette
	const FLinearColor ColBackdropDisconnected = SrgbHex(TEXT("#040816"), 0.78f);
	const FLinearColor ColBackdropConnected = SrgbHex(TEXT("#040816"), 0.68f);
	const FLinearColor ColModalSurface = SrgbHex(TEXT("#0E1526"), 0.96f);
	const FLinearColor ColInnerSurface = SrgbHex(TEXT("#0A101E"), 0.95f);
	const FLinearColor ColWellNormal = SrgbHex(TEXT("#080D18"), 1.0f);
	const FLinearColor ColWellFocused = SrgbHex(TEXT("#0C1526"), 1.0f);

	const FLinearColor ColGoldFrame = SrgbHex(TEXT("#CCA252"), 1.0f);
	const FLinearColor ColGoldBright = SrgbHex(TEXT("#FADA7A"), 1.0f);
	const FLinearColor ColGoldInner = SrgbHex(TEXT("#7A6034"), 1.0f);
	const FLinearColor ColTitleGold = SrgbHex(TEXT("#FFE5AA"), 1.0f);

	const FLinearColor ColCyanFocus = SrgbHex(TEXT("#64EAFF"), 1.0f);
	const FLinearColor ColBorderIdle = SrgbHex(TEXT("#3A4E6E"), 1.0f);

	const FLinearColor ColTextPrimary = SrgbHex(TEXT("#F4F8FF"), 1.0f);
	const FLinearColor ColTextSecondary = SrgbHex(TEXT("#B8CAE4"), 1.0f);
	const FLinearColor ColTextMuted = SrgbHex(TEXT("#7F95B5"), 1.0f);
	const FLinearColor ColCtaText = SrgbHex(TEXT("#101526"), 1.0f);

	const FLinearColor ColAzureAccent = SrgbHex(TEXT("#26ACF2"), 1.0f);
	const FLinearColor ColAzureText = SrgbHex(TEXT("#9CEAFF"), 1.0f);
	const FLinearColor ColCrimsonAccent = SrgbHex(TEXT("#E23A30"), 1.0f);
	const FLinearColor ColCrimsonText = SrgbHex(TEXT("#FFACA2"), 1.0f);

	const FLinearColor ColPresetIdle = SrgbHex(TEXT("#182740"), 1.0f);
	const FLinearColor ColPresetSelected = SrgbHex(TEXT("#18587A"), 1.0f);

	const FLinearColor ColErrorSurface = SrgbHex(TEXT("#2B1420"), 0.96f);
	const FLinearColor ColErrorBorder = SrgbHex(TEXT("#FF6E64"), 1.0f);
	const FLinearColor ColErrorTitle = SrgbHex(TEXT("#FFD2CC"), 1.0f);
	const FLinearColor ColErrorDetail = SrgbHex(TEXT("#FFB6AE"), 1.0f);
	const FLinearColor ColStatusConnected = SrgbHex(TEXT("#4ADE80"), 1.0f);
	const FLinearColor ColStatusError = SrgbHex(TEXT("#FF8A80"), 1.0f);

	FSlateBrush MakeRoundedWellBrush(const FLinearColor& Fill, const FLinearColor& Outline, float Thickness, float Radius = 3.0f)
	{
		FSlateBrush Brush;
		Brush.DrawAs = ESlateBrushDrawType::RoundedBox;
		Brush.TintColor = FSlateColor(Fill);
		Brush.OutlineSettings.CornerRadii = FVector4(Radius, Radius, Radius, Radius);
		Brush.OutlineSettings.Color = FSlateColor(Outline);
		Brush.OutlineSettings.Width = Thickness;
		Brush.OutlineSettings.RoundingType = ESlateBrushRoundingType::FixedRadius;
		return Brush;
	}

	FSlateBrush MakeGradientButtonBrush(UTexture2D* GradientTex, const FLinearColor& Tint)
	{
		FSlateBrush Brush;
		if (GradientTex != nullptr)
		{
			Brush.SetResourceObject(GradientTex);
			Brush.DrawAs = ESlateBrushDrawType::Image;
			Brush.ImageSize = FVector2D(32.0f, 64.0f);
			Brush.Tiling = ESlateBrushTileType::NoTile;
		}
		else
		{
			Brush.DrawAs = ESlateBrushDrawType::Box;
		}
		Brush.TintColor = FSlateColor(Tint);
		return Brush;
	}

	TSharedRef<SWidget> MakeLanePill(const FString& Label)
	{
		const FSlateBrush* WhiteBrush = FCoreStyle::Get().GetBrush(TEXT("GenericWhiteBox"));
		return SNew(SBorder)
			.BorderImage(WhiteBrush)
			.BorderBackgroundColor(SrgbHex(TEXT("#7A6034"), 0.85f))
			.Padding(FMargin(1.0f))
			[
				SNew(SBorder)
				.BorderImage(WhiteBrush)
				.BorderBackgroundColor(SrgbHex(TEXT("#0A101E"), 0.86f))
				.Padding(FMargin(7.0f, 2.0f))
				[
					SNew(STextBlock)
					.Text(FText::FromString(Label))
					.Font(FCoreStyle::GetDefaultFontStyle("Bold", 9))
					.ColorAndOpacity(ColTitleGold)
				]
			];
	}

	/**
	 * Ornate double-bevel gilded frame with 4 corner diamond filigree accents,
	 * matching the approved Rift of Runes modal silhouette.
	 */
	class SGildedFrameBorder : public SCompoundWidget
	{
	public:
		SLATE_BEGIN_ARGS(SGildedFrameBorder)
			: _Padding(FMargin(0.0f))
		{}
			SLATE_DEFAULT_SLOT(FArguments, Content)
			SLATE_ARGUMENT(FMargin, Padding)
		SLATE_END_ARGS()

		void Construct(const FArguments& InArgs)
		{
			ChildSlot
				.Padding(InArgs._Padding)
				[
					InArgs._Content.Widget
				];
		}

		virtual int32 OnPaint(
			const FPaintArgs& Args,
			const FGeometry& AllottedGeometry,
			const FSlateRect& MyCullingRect,
			FSlateWindowElementList& OutDrawElements,
			int32 LayerId,
			const FWidgetStyle& InWidgetStyle,
			bool bParentEnabled
		) const override
		{
			const FVector2f Size = AllottedGeometry.GetLocalSize();
			const FSlateBrush* WhiteBrush = FCoreStyle::Get().GetBrush(TEXT("GenericWhiteBox"));

			// Primary obsidian modal background
			FSlateDrawElement::MakeBox(
				OutDrawElements,
				LayerId,
				AllottedGeometry.ToPaintGeometry(),
				WhiteBrush,
				ESlateDrawEffect::None,
				ColModalSurface
			);

			// Paint child widgets inside the obsidian card
			const int32 ChildLayer = SCompoundWidget::OnPaint(
				Args,
				AllottedGeometry,
				MyCullingRect,
				OutDrawElements,
				LayerId + 1,
				InWidgetStyle,
				bParentEnabled
			);

			const int32 FrameLayer = ChildLayer + 1;

			// Top inner highlight sheen
			{
				TArray<FVector2f> TopHighlight = {
					FVector2f(18.0f, 3.0f),
					FVector2f(Size.X - 18.0f, 3.0f)
				};
				FSlateDrawElement::MakeLines(
					OutDrawElements,
					FrameLayer,
					AllottedGeometry.ToPaintGeometry(),
					TopHighlight,
					ESlateDrawEffect::None,
					SrgbHex(TEXT("#FADA7A"), 0.35f),
					true,
					1.0f
				);
			}

			// 6px inset inner engraved hairline
			{
				const float Inset = 6.0f;
				TArray<FVector2f> InnerRect = {
					FVector2f(Inset, Inset),
					FVector2f(Size.X - Inset, Inset),
					FVector2f(Size.X - Inset, Size.Y - Inset),
					FVector2f(Inset, Size.Y - Inset),
					FVector2f(Inset, Inset)
				};
				FSlateDrawElement::MakeLines(
					OutDrawElements,
					FrameLayer,
					AllottedGeometry.ToPaintGeometry(),
					InnerRect,
					ESlateDrawEffect::None,
					ColGoldInner,
					true,
					1.0f
				);
			}

			// Outer burnished gold frame
			{
				const float Outer = 1.0f;
				TArray<FVector2f> OuterRect = {
					FVector2f(Outer, Outer),
					FVector2f(Size.X - Outer, Outer),
					FVector2f(Size.X - Outer, Size.Y - Outer),
					FVector2f(Outer, Size.Y - Outer),
					FVector2f(Outer, Outer)
				};
				FSlateDrawElement::MakeLines(
					OutDrawElements,
					FrameLayer + 1,
					AllottedGeometry.ToPaintGeometry(),
					OuterRect,
					ESlateDrawEffect::None,
					ColGoldFrame,
					true,
					2.0f
				);
			}

			// Four corner diamond filigree brackets
			auto DrawCornerFiligree = [&](float X, float Y, float DirX, float DirY)
			{
				const float Arm = 28.0f;
				const float Step = 12.0f;

				// Diagonal filigree cut across corner
				TArray<FVector2f> Diag = {
					FVector2f(X + DirX * Arm, Y + DirY * 2.0f),
					FVector2f(X + DirX * 2.0f, Y + DirY * Arm)
				};
				FSlateDrawElement::MakeLines(
					OutDrawElements,
					FrameLayer + 2,
					AllottedGeometry.ToPaintGeometry(),
					Diag,
					ESlateDrawEffect::None,
					ColGoldFrame,
					true,
					1.5f
				);

				// Inner corner L-bracket
				TArray<FVector2f> Bracket = {
					FVector2f(X + DirX * Step, Y + DirY * 2.0f),
					FVector2f(X + DirX * Step, Y + DirY * Step),
					FVector2f(X + DirX * 2.0f, Y + DirY * Step)
				};
				FSlateDrawElement::MakeLines(
					OutDrawElements,
					FrameLayer + 2,
					AllottedGeometry.ToPaintGeometry(),
					Bracket,
					ESlateDrawEffect::None,
					ColGoldBright,
					true,
					1.25f
				);

				// Corner diamond jewel at the outer vertex
				const float D = 5.5f;
				const FVector2f C(X + DirX * 1.0f, Y + DirY * 1.0f);
				TArray<FVector2f> Diamond = {
					FVector2f(C.X, C.Y - D),
					FVector2f(C.X + D, C.Y),
					FVector2f(C.X, C.Y + D),
					FVector2f(C.X - D, C.Y),
					FVector2f(C.X, C.Y - D)
				};
				FSlateDrawElement::MakeLines(
					OutDrawElements,
					FrameLayer + 3,
					AllottedGeometry.ToPaintGeometry(),
					Diamond,
					ESlateDrawEffect::None,
					ColGoldBright,
					true,
					1.75f
				);
			};

			DrawCornerFiligree(0.0f, 0.0f, 1.0f, 1.0f);
			DrawCornerFiligree(Size.X, 0.0f, -1.0f, 1.0f);
			DrawCornerFiligree(0.0f, Size.Y, 1.0f, -1.0f);
			DrawCornerFiligree(Size.X, Size.Y, -1.0f, -1.0f);

			return FrameLayer + 3;
		}
	};
}

void SMobaArenaMenu::Construct(const FArguments& InArgs)
{
	IsConnectedAttr = InArgs._IsConnected;
	IsConnectingAttr = InArgs._IsConnecting;
	StatusTextAttr = InArgs._StatusText;
	ErrorTitleAttr = InArgs._ErrorTitle;
	ErrorDetailAttr = InArgs._ErrorDetail;

	OnConnectDelegate = InArgs._OnConnect;
	OnCancelConnectDelegate = InArgs._OnCancelConnect;
	OnEscapeDelegate = InArgs._OnEscape;
	OnResumeDelegate = InArgs._OnResume;
	OnDisconnectDelegate = InArgs._OnDisconnect;
	OnQuitDelegate = InArgs._OnQuit;

	SelectedBotCount = FMath::Clamp(InArgs._InitialBotCount, 0, 9);

	InitVisualAssetsAndStyles();

	const FSlateBrush* WhiteBrush = FCoreStyle::Get().GetBrush(TEXT("GenericWhiteBox"));

	ChildSlot
	[
		SNew(SBorder)
		.BorderImage(WhiteBrush)
		.BorderBackgroundColor_Lambda([this]() -> FSlateColor
		{
			return FSlateColor(IsConnectedAttr.Get(false) ? ColBackdropConnected : ColBackdropDisconnected);
		})
		.HAlign(HAlign_Fill)
		.VAlign(VAlign_Fill)
		.Padding(FMargin(24.0f, 18.0f))
		[
			SNew(SBox)
			.HAlign(HAlign_Center)
			.VAlign(VAlign_Center)
			[
				SNew(SScaleBox)
				.Stretch(EStretch::ScaleToFit)
				.StretchDirection(EStretchDirection::DownOnly)
				[
					SNew(SBox)
					.WidthOverride(1280.0f)
					[
						SNew(SGildedFrameBorder)
						[
							SNew(SVerticalBox)

							// Header with crest, title, subtitle & divider
							+ SVerticalBox::Slot()
							.AutoHeight()
							.Padding(36.0f, 18.0f, 36.0f, 0.0f)
							[
								BuildHeader()
							]

							// Two-column main content
							+ SVerticalBox::Slot()
							.AutoHeight()
							.Padding(36.0f, 18.0f, 36.0f, 22.0f)
							[
								SNew(SHorizontalBox)

								+ SHorizontalBox::Slot()
								.AutoWidth()
								[
									BuildLeftArenaColumn()
								]

								// Vertical hairline separator
								+ SHorizontalBox::Slot()
								.AutoWidth()
								.Padding(28.0f, 4.0f)
								[
									SNew(SBox)
									.WidthOverride(1.0f)
									[
										SNew(SBorder)
										.BorderImage(WhiteBrush)
										.BorderBackgroundColor(SrgbHex(TEXT("#7A6034"), 0.55f))
									]
								]

								+ SHorizontalBox::Slot()
								.FillWidth(1.0f)
								[
									BuildRightSetupColumn()
								]
							]

							// Footer controls strip + Exit to Desktop
							+ SVerticalBox::Slot()
							.AutoHeight()
							[
								BuildFooterBar()
							]
						]
					]
				]
			]
		]
	];

	if (ServerInput.IsValid())
	{
		ServerInput->SetText(FText::FromString(InArgs._InitialServerAddress));
	}
	if (NameInput.IsValid())
	{
		NameInput->SetText(FText::FromString(InArgs._InitialPlayerName));
	}
}

void SMobaArenaMenu::InitVisualAssetsAndStyles()
{
	CrestTexture = FMobaArenaArt::CreateMenuCrestTexture(192, 96);
	TacticalMapTexture = FMobaArenaArt::CreateMenuTacticalMapTexture(390);
	ButtonGradientTexture = FMobaArenaArt::CreateVerticalGradientTexture(32, 64);
	AzureBadgeTexture = FMobaArenaArt::CreateCrystalBadgeTexture(true, 64);
	CrimsonBadgeTexture = FMobaArenaArt::CreateCrystalBadgeTexture(false, 64);

	auto InitImageBrush = [](FSlateBrush& Brush, UTexture2D* Tex, const FVector2D& Size)
	{
		Brush = FSlateBrush();
		Brush.SetResourceObject(Tex);
		Brush.ImageSize = Size;
		Brush.DrawAs = ESlateBrushDrawType::Image;
		Brush.Tiling = ESlateBrushTileType::NoTile;
		Brush.TintColor = FSlateColor(FLinearColor::White);
	};

	InitImageBrush(CrestBrush, CrestTexture.Get(), FVector2D(156.0f, 78.0f));
	InitImageBrush(TacticalMapBrush, TacticalMapTexture.Get(), FVector2D(376.0f, 376.0f));
	InitImageBrush(AzureBadgeBrush, AzureBadgeTexture.Get(), FVector2D(28.0f, 28.0f));
	InitImageBrush(CrimsonBadgeBrush, CrimsonBadgeTexture.Get(), FVector2D(28.0f, 28.0f));

	// Editable text box styles
	InputBoxStyle = FCoreStyle::Get().GetWidgetStyle<FEditableTextBoxStyle>(TEXT("NormalEditableTextBox"));
	InputBoxStyle
		.SetBackgroundImageNormal(MakeRoundedWellBrush(ColWellNormal, ColBorderIdle, 1.25f, 3.0f))
		.SetBackgroundImageHovered(MakeRoundedWellBrush(SrgbHex(TEXT("#0A1220")), SrgbHex(TEXT("#527099")), 1.25f, 3.0f))
		.SetBackgroundImageFocused(MakeRoundedWellBrush(ColWellFocused, ColCyanFocus, 1.5f, 3.0f))
		.SetBackgroundImageReadOnly(MakeRoundedWellBrush(SrgbHex(TEXT("#070B14")), SrgbHex(TEXT("#27354D")), 1.0f, 3.0f))
		.SetBackgroundColor(FLinearColor::White)
		.SetForegroundColor(FSlateColor(ColTextPrimary))
		.SetFocusedForegroundColor(FSlateColor(ColTextPrimary))
		.SetReadOnlyForegroundColor(FSlateColor(ColTextMuted))
		.SetPadding(FMargin(12.0f, 9.0f))
		.SetFont(FCoreStyle::GetDefaultFontStyle("Regular", 13));

	CompactInputBoxStyle = InputBoxStyle;
	CompactInputBoxStyle
		.SetPadding(FMargin(6.0f, 5.0f))
		.SetFont(FCoreStyle::GetDefaultFontStyle("Bold", 12));

	// Primary burnished gold CTA button style
	PrimaryGoldButtonStyle = FCoreStyle::Get().GetWidgetStyle<FButtonStyle>(TEXT("Button"));
	PrimaryGoldButtonStyle
		.SetNormal(MakeGradientButtonBrush(ButtonGradientTexture.Get(), SrgbHex(TEXT("#FFE394"))))
		.SetHovered(MakeGradientButtonBrush(ButtonGradientTexture.Get(), SrgbHex(TEXT("#FFF0B8"))))
		.SetPressed(MakeGradientButtonBrush(ButtonGradientTexture.Get(), SrgbHex(TEXT("#D99B38"))))
		.SetDisabled(MakeGradientButtonBrush(ButtonGradientTexture.Get(), SrgbHex(TEXT("#5A4D33"))))
		.SetNormalPadding(FMargin(16.0f, 10.0f))
		.SetPressedPadding(FMargin(16.0f, 11.0f, 16.0f, 9.0f));

	// Danger / Cancel / Disconnect button style
	DangerButtonStyle = FCoreStyle::Get().GetWidgetStyle<FButtonStyle>(TEXT("Button"));
	DangerButtonStyle
		.SetNormal(MakeGradientButtonBrush(ButtonGradientTexture.Get(), SrgbHex(TEXT("#5E1D22"))))
		.SetHovered(MakeGradientButtonBrush(ButtonGradientTexture.Get(), SrgbHex(TEXT("#7D262D"))))
		.SetPressed(MakeGradientButtonBrush(ButtonGradientTexture.Get(), SrgbHex(TEXT("#451418"))))
		.SetDisabled(MakeGradientButtonBrush(ButtonGradientTexture.Get(), SrgbHex(TEXT("#2D1519"))))
		.SetNormalPadding(FMargin(14.0f, 9.0f))
		.SetPressedPadding(FMargin(14.0f, 10.0f, 14.0f, 8.0f));

	// Exit to Desktop button style
	ExitButtonStyle = FCoreStyle::Get().GetWidgetStyle<FButtonStyle>(TEXT("Button"));
	ExitButtonStyle
		.SetNormal(MakeGradientButtonBrush(ButtonGradientTexture.Get(), SrgbHex(TEXT("#1A2438"))))
		.SetHovered(MakeGradientButtonBrush(ButtonGradientTexture.Get(), SrgbHex(TEXT("#4A1F28"))))
		.SetPressed(MakeGradientButtonBrush(ButtonGradientTexture.Get(), SrgbHex(TEXT("#33151B"))))
		.SetDisabled(MakeGradientButtonBrush(ButtonGradientTexture.Get(), SrgbHex(TEXT("#111827"))))
		.SetNormalPadding(FMargin(16.0f, 8.0f))
		.SetPressedPadding(FMargin(16.0f, 9.0f, 16.0f, 7.0f));

	// Preset card button style (tinted dynamically via ButtonColorAndOpacity_Lambda)
	PresetButtonStyle = FCoreStyle::Get().GetWidgetStyle<FButtonStyle>(TEXT("Button"));
	PresetButtonStyle
		.SetNormal(MakeGradientButtonBrush(ButtonGradientTexture.Get(), FLinearColor(1.0f, 1.0f, 1.0f, 1.0f)))
		.SetHovered(MakeGradientButtonBrush(ButtonGradientTexture.Get(), FLinearColor(1.24f, 1.24f, 1.24f, 1.0f)))
		.SetPressed(MakeGradientButtonBrush(ButtonGradientTexture.Get(), FLinearColor(0.75f, 0.75f, 0.75f, 1.0f)))
		.SetDisabled(MakeGradientButtonBrush(ButtonGradientTexture.Get(), FLinearColor(0.55f, 0.55f, 0.55f, 0.85f)))
		.SetNormalPadding(FMargin(8.0f, 10.0f))
		.SetPressedPadding(FMargin(8.0f, 11.0f, 8.0f, 9.0f));
}

TSharedRef<SWidget> SMobaArenaMenu::BuildHeader()
{
	const FSlateBrush* WhiteBrush = FCoreStyle::Get().GetBrush(TEXT("GenericWhiteBox"));

	return SNew(SVerticalBox)

		// Crest emblem
		+ SVerticalBox::Slot()
		.AutoHeight()
		.HAlign(HAlign_Center)
		.Padding(0.0f, 0.0f, 0.0f, 4.0f)
		[
			SNew(SBox)
			.WidthOverride(156.0f)
			.HeightOverride(78.0f)
			[
				SNew(SImage)
				.Image(&CrestBrush)
			]
		]

		// Title
		+ SVerticalBox::Slot()
		.AutoHeight()
		.HAlign(HAlign_Center)
		.Padding(0.0f, 0.0f, 0.0f, 4.0f)
		[
			SNew(STextBlock)
			.Text(FText::FromString(TEXT("RIFT OF RUNES")))
			.Font(FCoreStyle::GetDefaultFontStyle("Bold", 28))
			.ColorAndOpacity(ColTitleGold)
			.ShadowOffset(FVector2D(0.0f, 2.0f))
			.ShadowColorAndOpacity(FLinearColor(0.0f, 0.0f, 0.0f, 0.65f))
		]

		// Subtitle
		+ SVerticalBox::Slot()
		.AutoHeight()
		.HAlign(HAlign_Center)
		.Padding(0.0f, 0.0f, 0.0f, 12.0f)
		[
			SNew(STextBlock)
			.Text(FText::FromString(TEXT("ARCANE 3-LANE ARENA  ·  AUTHORITATIVE MULTIPLAYER")))
			.Font(FCoreStyle::GetDefaultFontStyle("Regular", 11))
			.ColorAndOpacity(ColGoldFrame)
		]

		// Ornamental gold divider
		+ SVerticalBox::Slot()
		.AutoHeight()
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.FillWidth(1.0f)
			.VAlign(VAlign_Center)
			[
				SNew(SBox)
				.HeightOverride(1.0f)
				[
					SNew(SBorder)
					.BorderImage(WhiteBrush)
					.BorderBackgroundColor(SrgbHex(TEXT("#7A6034"), 0.75f))
				]
			]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(10.0f, 0.0f)
			[
				SNew(STextBlock)
				.Text(FText::FromString(TEXT("◆")))
				.Font(FCoreStyle::GetDefaultFontStyle("Bold", 9))
				.ColorAndOpacity(ColGoldBright)
			]
			+ SHorizontalBox::Slot()
			.FillWidth(1.0f)
			.VAlign(VAlign_Center)
			[
				SNew(SBox)
				.HeightOverride(1.0f)
				[
					SNew(SBorder)
					.BorderImage(WhiteBrush)
					.BorderBackgroundColor(SrgbHex(TEXT("#7A6034"), 0.75f))
				]
			]
		];
}

TSharedRef<SWidget> SMobaArenaMenu::BuildLeftArenaColumn()
{
	const FSlateBrush* WhiteBrush = FCoreStyle::Get().GetBrush(TEXT("GenericWhiteBox"));

	return SNew(SBox)
		.WidthOverride(420.0f)
		[
			SNew(SVerticalBox)

			// Section eyebrow header
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0.0f, 0.0f, 0.0f, 12.0f)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot()
				.FillWidth(1.0f)
				.VAlign(VAlign_Bottom)
				[
					SNew(STextBlock)
					.Text(FText::FromString(TEXT("THREE-LANE ARENA")))
					.Font(FCoreStyle::GetDefaultFontStyle("Bold", 14))
					.ColorAndOpacity(ColTitleGold)
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Bottom)
				[
					SNew(STextBlock)
					.Text(FText::FromString(TEXT("120 × 120 M")))
					.Font(FCoreStyle::GetDefaultFontStyle("Bold", 11))
					.ColorAndOpacity(ColGoldFrame)
				]
			]

			// Tactical map preview framed in gold hairline
			+ SVerticalBox::Slot()
			.AutoHeight()
			.HAlign(HAlign_Center)
			.Padding(0.0f, 0.0f, 0.0f, 14.0f)
			[
				SNew(SBorder)
				.BorderImage(WhiteBrush)
				.BorderBackgroundColor(ColGoldInner)
				.Padding(FMargin(1.5f))
				[
					SNew(SBorder)
					.BorderImage(WhiteBrush)
					.BorderBackgroundColor(ColInnerSurface)
					.Padding(FMargin(4.0f))
					[
						SNew(SBox)
						.WidthOverride(376.0f)
						.HeightOverride(376.0f)
						[
							SNew(SOverlay)

							+ SOverlay::Slot()
							[
								SNew(SImage)
								.Image(&TacticalMapBrush)
							]

							// TOP lane pill
							+ SOverlay::Slot()
							.HAlign(HAlign_Left)
							.VAlign(VAlign_Top)
							.Padding(56.0f, 54.0f, 0.0f, 0.0f)
							[
								MakeLanePill(TEXT("TOP"))
							]

							// MID lane pill
							+ SOverlay::Slot()
							.HAlign(HAlign_Center)
							.VAlign(VAlign_Center)
							.Padding(24.0f, 18.0f, 0.0f, 0.0f)
							[
								MakeLanePill(TEXT("MID"))
							]

							// BOT lane pill
							+ SOverlay::Slot()
							.HAlign(HAlign_Right)
							.VAlign(VAlign_Bottom)
							.Padding(0.0f, 0.0f, 52.0f, 58.0f)
							[
								MakeLanePill(TEXT("BOT"))
							]
						]
					]
				]
			]

			// Two side-by-side faction cards
			+ SVerticalBox::Slot()
			.AutoHeight()
			[
				SNew(SHorizontalBox)

				// Azure Sanctuary card
				+ SHorizontalBox::Slot()
				.FillWidth(1.0f)
				.Padding(0.0f, 0.0f, 6.0f, 0.0f)
				[
					SNew(SBorder)
					.BorderImage(WhiteBrush)
					.BorderBackgroundColor(ColAzureAccent.CopyWithNewOpacity(0.45f))
					.Padding(FMargin(1.0f))
					[
						SNew(SBorder)
						.BorderImage(WhiteBrush)
						.BorderBackgroundColor(ColInnerSurface)
						.Padding(FMargin(10.0f, 8.0f))
						[
							SNew(SHorizontalBox)
							+ SHorizontalBox::Slot()
							.AutoWidth()
							.VAlign(VAlign_Center)
							.Padding(0.0f, 0.0f, 8.0f, 0.0f)
							[
								SNew(SBox)
								.WidthOverride(28.0f)
								.HeightOverride(28.0f)
								[
									SNew(SImage)
									.Image(&AzureBadgeBrush)
								]
							]
							+ SHorizontalBox::Slot()
							.FillWidth(1.0f)
							.VAlign(VAlign_Center)
							[
								SNew(SVerticalBox)
								+ SVerticalBox::Slot()
								.AutoHeight()
								[
									SNew(STextBlock)
									.Text(FText::FromString(TEXT("AZURE SANCTUM")))
									.Font(FCoreStyle::GetDefaultFontStyle("Bold", 10))
									.ColorAndOpacity(ColAzureText)
								]
								+ SVerticalBox::Slot()
								.AutoHeight()
								.Padding(0.0f, 2.0f, 0.0f, 0.0f)
								[
									SNew(STextBlock)
									.Text(FText::FromString(TEXT("Bottom-Left · 6 Towers")))
									.Font(FCoreStyle::GetDefaultFontStyle("Regular", 9))
									.ColorAndOpacity(ColTextMuted)
								]
							]
						]
					]
				]

				// Crimson Stronghold card
				+ SHorizontalBox::Slot()
				.FillWidth(1.0f)
				.Padding(6.0f, 0.0f, 0.0f, 0.0f)
				[
					SNew(SBorder)
					.BorderImage(WhiteBrush)
					.BorderBackgroundColor(ColCrimsonAccent.CopyWithNewOpacity(0.45f))
					.Padding(FMargin(1.0f))
					[
						SNew(SBorder)
						.BorderImage(WhiteBrush)
						.BorderBackgroundColor(ColInnerSurface)
						.Padding(FMargin(10.0f, 8.0f))
						[
							SNew(SHorizontalBox)
							+ SHorizontalBox::Slot()
							.AutoWidth()
							.VAlign(VAlign_Center)
							.Padding(0.0f, 0.0f, 8.0f, 0.0f)
							[
								SNew(SBox)
								.WidthOverride(28.0f)
								.HeightOverride(28.0f)
								[
									SNew(SImage)
									.Image(&CrimsonBadgeBrush)
								]
							]
							+ SHorizontalBox::Slot()
							.FillWidth(1.0f)
							.VAlign(VAlign_Center)
							[
								SNew(SVerticalBox)
								+ SVerticalBox::Slot()
								.AutoHeight()
								[
									SNew(STextBlock)
									.Text(FText::FromString(TEXT("CRIMSON PACT")))
									.Font(FCoreStyle::GetDefaultFontStyle("Bold", 10))
									.ColorAndOpacity(ColCrimsonText)
								]
								+ SVerticalBox::Slot()
								.AutoHeight()
								.Padding(0.0f, 2.0f, 0.0f, 0.0f)
								[
									SNew(STextBlock)
									.Text(FText::FromString(TEXT("Top-Right · 6 Towers")))
									.Font(FCoreStyle::GetDefaultFontStyle("Regular", 9))
									.ColorAndOpacity(ColTextMuted)
								]
							]
						]
					]
				]
			]
		];
}

TSharedRef<SWidget> SMobaArenaMenu::BuildRightSetupColumn()
{
	const FSlateBrush* WhiteBrush = FCoreStyle::Get().GetBrush(TEXT("GenericWhiteBox"));

	return SNew(SVerticalBox)

		// Dynamic section header
		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(0.0f, 0.0f, 0.0f, 14.0f)
		[
			SNew(STextBlock)
			.Text_Lambda([this]() -> FText
			{
				return IsConnectedAttr.Get(false)
					? FText::FromString(TEXT("ACTIVE MATCH SESSION"))
					: FText::FromString(TEXT("MATCH & BOT SETUP"));
			})
			.Font(FCoreStyle::GetDefaultFontStyle("Bold", 16))
			.ColorAndOpacity_Lambda([this]() -> FSlateColor
			{
				return FSlateColor(IsConnectedAttr.Get(false) ? ColCyanFocus : ColTitleGold);
			})
		]

		// Error Callout Banner (shown whenever ErrorTitle is non-empty)
		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(0.0f, 0.0f, 0.0f, 14.0f)
		[
			SNew(SBorder)
			.Visibility_Lambda([this]() -> EVisibility
			{
				return ErrorTitleAttr.Get(FString()).IsEmpty() ? EVisibility::Collapsed : EVisibility::Visible;
			})
			.BorderImage(WhiteBrush)
			.BorderBackgroundColor(ColErrorBorder)
			.Padding(FMargin(1.5f))
			[
				SNew(SBorder)
				.BorderImage(WhiteBrush)
				.BorderBackgroundColor(ColErrorSurface)
				.Padding(FMargin(14.0f, 10.0f))
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot()
					.AutoWidth()
					.VAlign(VAlign_Top)
					.Padding(0.0f, 0.0f, 10.0f, 0.0f)
					[
						SNew(STextBlock)
						.Text(FText::FromString(TEXT("⚠")))
						.Font(FCoreStyle::GetDefaultFontStyle("Bold", 15))
						.ColorAndOpacity(ColErrorBorder)
					]
					+ SHorizontalBox::Slot()
					.FillWidth(1.0f)
					.VAlign(VAlign_Center)
					[
						SNew(SVerticalBox)
						+ SVerticalBox::Slot()
						.AutoHeight()
						[
							SNew(STextBlock)
							.Text_Lambda([this]() { return FText::FromString(ErrorTitleAttr.Get(FString())); })
							.Font(FCoreStyle::GetDefaultFontStyle("Bold", 11))
							.ColorAndOpacity(ColErrorTitle)
							.AutoWrapText(true)
						]
						+ SVerticalBox::Slot()
						.AutoHeight()
						.Padding(0.0f, 3.0f, 0.0f, 0.0f)
						[
							SNew(STextBlock)
							.Visibility_Lambda([this]() -> EVisibility
							{
								return ErrorDetailAttr.Get(FString()).IsEmpty() ? EVisibility::Collapsed : EVisibility::Visible;
							})
							.Text_Lambda([this]() { return FText::FromString(ErrorDetailAttr.Get(FString())); })
							.Font(FCoreStyle::GetDefaultFontStyle("Regular", 10))
							.ColorAndOpacity(ColErrorDetail)
							.AutoWrapText(true)
						]
					]
				]
			]
		]

		// In-Match Controls (visible when connected)
		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(0.0f, 0.0f, 0.0f, 14.0f)
		[
			SNew(SVerticalBox)
			.Visibility_Lambda([this]() -> EVisibility
			{
				return IsConnectedAttr.Get(false) ? EVisibility::Visible : EVisibility::Collapsed;
			})

			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0.0f, 0.0f, 0.0f, 10.0f)
			[
				SNew(SHorizontalBox)

				// Resume Match (Gold)
				+ SHorizontalBox::Slot()
				.FillWidth(1.0f)
				.Padding(0.0f, 0.0f, 6.0f, 0.0f)
				[
					SNew(SBorder)
					.BorderImage(WhiteBrush)
					.BorderBackgroundColor(ColGoldBright)
					.Padding(FMargin(1.5f))
					[
						SNew(SBox)
						.HeightOverride(44.0f)
						[
							SNew(SButton)
							.ButtonStyle(&PrimaryGoldButtonStyle)
							.HAlign(HAlign_Center)
							.VAlign(VAlign_Center)
							.OnClicked(this, &SMobaArenaMenu::HandleResumeClicked)
							[
								SNew(STextBlock)
								.Text(FText::FromString(TEXT("RESUME MATCH (ESC)")))
								.Font(FCoreStyle::GetDefaultFontStyle("Bold", 12))
								.ColorAndOpacity(ColCtaText)
							]
						]
					]
				]

				// Disconnect from Server (Crimson)
				+ SHorizontalBox::Slot()
				.FillWidth(1.0f)
				.Padding(6.0f, 0.0f, 0.0f, 0.0f)
				[
					SNew(SBorder)
					.BorderImage(WhiteBrush)
					.BorderBackgroundColor(SrgbHex(TEXT("#E23A30"), 0.70f))
					.Padding(FMargin(1.5f))
					[
						SNew(SBox)
						.HeightOverride(44.0f)
						[
							SNew(SButton)
							.ButtonStyle(&DangerButtonStyle)
							.HAlign(HAlign_Center)
							.VAlign(VAlign_Center)
							.OnClicked(this, &SMobaArenaMenu::HandleDisconnectClicked)
							[
								SNew(STextBlock)
								.Text(FText::FromString(TEXT("DISCONNECT FROM SERVER")))
								.Font(FCoreStyle::GetDefaultFontStyle("Bold", 11))
								.ColorAndOpacity(SrgbHex(TEXT("#FFDAD6")))
							]
						]
					]
				]
			]

			// Divider above reconnect form
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0.0f, 4.0f, 0.0f, 2.0f)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot()
				.FillWidth(1.0f)
				.VAlign(VAlign_Center)
				[
					SNew(SBox)
					.HeightOverride(1.0f)
					[
						SNew(SBorder)
						.BorderImage(WhiteBrush)
						.BorderBackgroundColor(SrgbHex(TEXT("#7A6034"), 0.55f))
					]
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(10.0f, 0.0f)
				[
					SNew(STextBlock)
					.Text(FText::FromString(TEXT("SWITCH SERVER OR RECONNECT")))
					.Font(FCoreStyle::GetDefaultFontStyle("Bold", 9))
					.ColorAndOpacity(ColGoldFrame)
				]
				+ SHorizontalBox::Slot()
				.FillWidth(1.0f)
				.VAlign(VAlign_Center)
				[
					SNew(SBox)
					.HeightOverride(1.0f)
					[
						SNew(SBorder)
						.BorderImage(WhiteBrush)
						.BorderBackgroundColor(SrgbHex(TEXT("#7A6034"), 0.55f))
					]
				]
			]
		]

		// Server Endpoint
		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(0.0f, 0.0f, 0.0f, 5.0f)
		[
			SNew(STextBlock)
			.Text(FText::FromString(TEXT("SERVER ENDPOINT")))
			.Font(FCoreStyle::GetDefaultFontStyle("Bold", 10))
			.ColorAndOpacity(ColGoldFrame)
		]

		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(0.0f, 0.0f, 0.0f, 14.0f)
		[
			SAssignNew(ServerInput, SEditableTextBox)
			.Style(&InputBoxStyle)
			.HintText(FText::FromString(TEXT("host:port (e.g. 127.0.0.1:7777)")))
			.IsEnabled_Lambda([this]() { return !IsConnectingAttr.Get(false); })
			.OnTextCommitted(this, &SMobaArenaMenu::HandleInputCommitted)
		]

		// Champion Callsign
		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(0.0f, 0.0f, 0.0f, 5.0f)
		[
			SNew(STextBlock)
			.Text(FText::FromString(TEXT("CHAMPION CALLSIGN")))
			.Font(FCoreStyle::GetDefaultFontStyle("Bold", 10))
			.ColorAndOpacity(ColGoldFrame)
		]

		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(0.0f, 0.0f, 0.0f, 16.0f)
		[
			SAssignNew(NameInput, SEditableTextBox)
			.Style(&InputBoxStyle)
			.HintText(FText::FromString(TEXT("Archmage")))
			.IsEnabled_Lambda([this]() { return !IsConnectingAttr.Get(false); })
			.OnTextCommitted(this, &SMobaArenaMenu::HandleInputCommitted)
		]

		// Bot Match Presets
		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(0.0f, 0.0f, 0.0f, 6.0f)
		[
			SNew(STextBlock)
			.Text(FText::FromString(TEXT("BOT MATCH")))
			.Font(FCoreStyle::GetDefaultFontStyle("Bold", 10))
			.ColorAndOpacity(ColGoldFrame)
		]

		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(0.0f, 0.0f, 0.0f, 10.0f)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.FillWidth(1.0f)
			.Padding(0.0f, 0.0f, 5.0f, 0.0f)
			[
				BuildBotPresetCard(TEXT("SOLO"), TEXT("0 Bots"), 0)
			]
			+ SHorizontalBox::Slot()
			.FillWidth(1.0f)
			.Padding(5.0f, 0.0f)
			[
				BuildBotPresetCard(TEXT("1v1 DUEL"), TEXT("1 Bot"), 1)
			]
			+ SHorizontalBox::Slot()
			.FillWidth(1.0f)
			.Padding(5.0f, 0.0f)
			[
				BuildBotPresetCard(TEXT("3v3 TWISTED"), TEXT("5 Bots"), 5)
			]
			+ SHorizontalBox::Slot()
			.FillWidth(1.0f)
			.Padding(5.0f, 0.0f, 0.0f, 0.0f)
			[
				BuildBotPresetCard(TEXT("5v5 CLASSIC"), TEXT("9 Bots"), 9)
			]
		]

		// Inline auto-balance note + custom bot count box
		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(0.0f, 0.0f, 0.0f, 16.0f)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.FillWidth(1.0f)
			.VAlign(VAlign_Center)
			[
				SNew(STextBlock)
				.Text(FText::FromString(TEXT("Teams assigned automatically")))
				.Font(FCoreStyle::GetDefaultFontStyle("Regular", 10))
				.ColorAndOpacity(ColTextMuted)
			]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(0.0f, 0.0f, 8.0f, 0.0f)
			[
				SNew(STextBlock)
				.Text(FText::FromString(TEXT("AI hero bots (0–9):")))
				.Font(FCoreStyle::GetDefaultFontStyle("Regular", 10))
				.ColorAndOpacity(ColTextSecondary)
			]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			[
				SNew(SBox)
				.WidthOverride(56.0f)
				[
					SAssignNew(BotsInput, SEditableTextBox)
					.Style(&CompactInputBoxStyle)
					.Justification(ETextJustify::Center)
					.Text(FText::AsNumber(SelectedBotCount))
					.IsEnabled_Lambda([this]() { return !IsConnectingAttr.Get(false); })
					.OnTextChanged(this, &SMobaArenaMenu::HandleBotsTextChanged)
					.OnTextCommitted(this, &SMobaArenaMenu::HandleInputCommitted)
				]
			]
		]

		// Live Status Line
		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(0.0f, 0.0f, 0.0f, 14.0f)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(0.0f, 0.0f, 8.0f, 0.0f)
			[
				SNew(STextBlock)
				.Text_Lambda([this]() -> FText
				{
					if (IsConnectingAttr.Get(false))
					{
						return FText::FromString(TEXT("◆"));
					}
					if (!ErrorTitleAttr.Get(FString()).IsEmpty())
					{
						return FText::FromString(TEXT("⚠"));
					}
					if (IsConnectedAttr.Get(false))
					{
						return FText::FromString(TEXT("●"));
					}
					return FText::FromString(TEXT("◇"));
				})
				.Font(FCoreStyle::GetDefaultFontStyle("Bold", 11))
				.ColorAndOpacity_Lambda([this]() -> FSlateColor
				{
					if (IsConnectingAttr.Get(false))
					{
						return FSlateColor(ColCyanFocus);
					}
					if (!ErrorTitleAttr.Get(FString()).IsEmpty())
					{
						return FSlateColor(ColStatusError);
					}
					if (IsConnectedAttr.Get(false))
					{
						return FSlateColor(ColStatusConnected);
					}
					return FSlateColor(ColTextSecondary);
				})
			]
			+ SHorizontalBox::Slot()
			.FillWidth(1.0f)
			.VAlign(VAlign_Center)
			[
				SNew(STextBlock)
				.Text_Lambda([this]() { return FText::FromString(StatusTextAttr.Get(TEXT("Ready to connect"))); })
				.Font(FCoreStyle::GetDefaultFontStyle("Regular", 11))
				.ColorAndOpacity_Lambda([this]() -> FSlateColor
				{
					if (IsConnectingAttr.Get(false))
					{
						return FSlateColor(ColCyanFocus);
					}
					if (!ErrorTitleAttr.Get(FString()).IsEmpty())
					{
						return FSlateColor(ColStatusError);
					}
					if (IsConnectedAttr.Get(false))
					{
						return FSlateColor(ColStatusConnected);
					}
					return FSlateColor(ColTextSecondary);
				})
				.AutoWrapText(true)
			]
		]

		// Primary Gold CTA Button (hidden while connecting)
		+ SVerticalBox::Slot()
		.AutoHeight()
		[
			SNew(SBorder)
			.Visibility_Lambda([this]() -> EVisibility
			{
				return IsConnectingAttr.Get(false) ? EVisibility::Collapsed : EVisibility::Visible;
			})
			.BorderImage(WhiteBrush)
			.BorderBackgroundColor(ColGoldBright)
			.Padding(FMargin(1.5f))
			[
				SNew(SBox)
				.HeightOverride(50.0f)
				[
					SNew(SButton)
					.ButtonStyle(&PrimaryGoldButtonStyle)
					.HAlign(HAlign_Center)
					.VAlign(VAlign_Center)
					.OnClicked(this, &SMobaArenaMenu::HandleConnectClicked)
					[
						SNew(STextBlock)
						.Text_Lambda([this]() -> FText
						{
							if (!ErrorTitleAttr.Get(FString()).IsEmpty())
							{
								return FText::FromString(TEXT("◆   RETRY CONNECTION   ◆"));
							}
							if (IsConnectedAttr.Get(false))
							{
								return FText::FromString(TEXT("◆   RECONNECT TO ENDPOINT   ◆"));
							}
							return FText::FromString(TEXT("◆   ENTER THE RIFT   ◆"));
						})
						.Font(FCoreStyle::GetDefaultFontStyle("Bold", 15))
						.ColorAndOpacity(ColCtaText)
					]
				]
			]
		]

		// Cancel Connection Button (visible while connecting)
		+ SVerticalBox::Slot()
		.AutoHeight()
		[
			SNew(SBorder)
			.Visibility_Lambda([this]() -> EVisibility
			{
				return IsConnectingAttr.Get(false) ? EVisibility::Visible : EVisibility::Collapsed;
			})
			.BorderImage(WhiteBrush)
			.BorderBackgroundColor(ColErrorBorder)
			.Padding(FMargin(1.5f))
			[
				SNew(SBox)
				.HeightOverride(50.0f)
				[
					SNew(SButton)
					.ButtonStyle(&DangerButtonStyle)
					.HAlign(HAlign_Center)
					.VAlign(VAlign_Center)
					.OnClicked(this, &SMobaArenaMenu::HandleCancelConnectClicked)
					[
						SNew(STextBlock)
						.Text(FText::FromString(TEXT("CANCEL CONNECTION (ESC)")))
						.Font(FCoreStyle::GetDefaultFontStyle("Bold", 14))
						.ColorAndOpacity(SrgbHex(TEXT("#FFDAD6")))
					]
				]
			]
		];
}

TSharedRef<SWidget> SMobaArenaMenu::BuildFooterBar()
{
	const FSlateBrush* WhiteBrush = FCoreStyle::Get().GetBrush(TEXT("GenericWhiteBox"));

	return SNew(SVerticalBox)

		// Top gold hairline
		+ SVerticalBox::Slot()
		.AutoHeight()
		[
			SNew(SBox)
			.HeightOverride(1.0f)
			[
				SNew(SBorder)
				.BorderImage(WhiteBrush)
				.BorderBackgroundColor(SrgbHex(TEXT("#7A6034"), 0.75f))
			]
		]

		// Footer strip
		+ SVerticalBox::Slot()
		.AutoHeight()
		[
			SNew(SBorder)
			.BorderImage(WhiteBrush)
			.BorderBackgroundColor(ColInnerSurface)
			.Padding(FMargin(28.0f, 12.0f))
			[
				SNew(SHorizontalBox)

				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(0.0f, 0.0f, 14.0f, 0.0f)
				[
					SNew(STextBlock)
					.Text(FText::FromString(TEXT("CONTROLS")))
					.Font(FCoreStyle::GetDefaultFontStyle("Bold", 9))
					.ColorAndOpacity(ColGoldFrame)
				]

				+ SHorizontalBox::Slot()
				.FillWidth(1.0f)
				.VAlign(VAlign_Center)
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot().AutoWidth().Padding(0.0f, 0.0f, 12.0f, 0.0f)
					[
						BuildKeycapHint(TEXT("RMB"), TEXT("Move/Attack"))
					]
					+ SHorizontalBox::Slot().AutoWidth().Padding(0.0f, 0.0f, 12.0f, 0.0f)
					[
						BuildKeycapHint(TEXT("A+LMB"), TEXT("Attack-Move"))
					]
					+ SHorizontalBox::Slot().AutoWidth().Padding(0.0f, 0.0f, 12.0f, 0.0f)
					[
						BuildKeycapHint(TEXT("Q W E R"), TEXT("Spells"))
					]
					+ SHorizontalBox::Slot().AutoWidth().Padding(0.0f, 0.0f, 12.0f, 0.0f)
					[
						BuildKeycapHint(TEXT("B"), TEXT("Relics"))
					]
					+ SHorizontalBox::Slot().AutoWidth().Padding(0.0f, 0.0f, 12.0f, 0.0f)
					[
						BuildKeycapHint(TEXT("Space"), TEXT("Center"))
					]
					+ SHorizontalBox::Slot().AutoWidth()
					[
						BuildKeycapHint(TEXT("Esc"), TEXT("Menu"))
					]
				]

				// Exit to Desktop button (always enabled even while connecting)
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(16.0f, 0.0f, 0.0f, 0.0f)
				[
					SNew(SBorder)
					.BorderImage(WhiteBrush)
					.BorderBackgroundColor(SrgbHex(TEXT("#7A3844"), 0.85f))
					.Padding(FMargin(1.25f))
					[
						SNew(SBox)
						.MinDesiredWidth(170.0f)
						.HeightOverride(38.0f)
						[
							SNew(SButton)
							.ButtonStyle(&ExitButtonStyle)
							.HAlign(HAlign_Center)
							.VAlign(VAlign_Center)
							.OnClicked(this, &SMobaArenaMenu::HandleQuitClicked)
							[
								SNew(STextBlock)
								.Text(FText::FromString(TEXT("EXIT TO DESKTOP")))
								.Font(FCoreStyle::GetDefaultFontStyle("Bold", 11))
								.ColorAndOpacity(SrgbHex(TEXT("#D8E4F8")))
							]
						]
					]
				]
			]
		];
}

TSharedRef<SWidget> SMobaArenaMenu::BuildBotPresetCard(const FString& Title, const FString& Subtitle, int32 BotCount)
{
	const FSlateBrush* WhiteBrush = FCoreStyle::Get().GetBrush(TEXT("GenericWhiteBox"));

	return SNew(SBorder)
		.BorderImage(WhiteBrush)
		.BorderBackgroundColor_Lambda([this, BotCount]() -> FSlateColor
		{
			return FSlateColor((SelectedBotCount == BotCount) ? ColCyanFocus : ColBorderIdle);
		})
		.Padding(FMargin(1.5f))
		[
			SNew(SButton)
			.ButtonStyle(&PresetButtonStyle)
			.ButtonColorAndOpacity_Lambda([this, BotCount]() -> FSlateColor
			{
				return FSlateColor((SelectedBotCount == BotCount) ? ColPresetSelected : ColPresetIdle);
			})
			.IsEnabled_Lambda([this]() { return !IsConnectingAttr.Get(false); })
			.HAlign(HAlign_Fill)
			.VAlign(VAlign_Fill)
			.OnClicked(this, &SMobaArenaMenu::HandleBotPresetClicked, BotCount)
			[
				SNew(SOverlay)

				+ SOverlay::Slot()
				.HAlign(HAlign_Center)
				.VAlign(VAlign_Center)
				.Padding(4.0f, 4.0f)
				[
					SNew(SVerticalBox)
					+ SVerticalBox::Slot()
					.AutoHeight()
					.HAlign(HAlign_Center)
					[
						SNew(STextBlock)
						.Text(FText::FromString(Title))
						.Font(FCoreStyle::GetDefaultFontStyle("Bold", 12))
						.ColorAndOpacity_Lambda([this, BotCount]() -> FSlateColor
						{
							return FSlateColor((SelectedBotCount == BotCount) ? ColTextPrimary : ColTextSecondary);
						})
					]
					+ SVerticalBox::Slot()
					.AutoHeight()
					.HAlign(HAlign_Center)
					.Padding(0.0f, 2.0f, 0.0f, 0.0f)
					[
						SNew(STextBlock)
						.Text(FText::FromString(Subtitle))
						.Font(FCoreStyle::GetDefaultFontStyle("Regular", 9))
						.ColorAndOpacity_Lambda([this, BotCount]() -> FSlateColor
						{
							return FSlateColor((SelectedBotCount == BotCount) ? ColAzureText : ColTextMuted);
						})
					]
				]

				+ SOverlay::Slot()
				.HAlign(HAlign_Right)
				.VAlign(VAlign_Top)
				.Padding(0.0f, 0.0f, 2.0f, 0.0f)
				[
					SNew(STextBlock)
					.Visibility_Lambda([this, BotCount]() -> EVisibility
					{
						return (SelectedBotCount == BotCount) ? EVisibility::Visible : EVisibility::Collapsed;
					})
					.Text(FText::FromString(TEXT("✓")))
					.Font(FCoreStyle::GetDefaultFontStyle("Bold", 10))
					.ColorAndOpacity(ColCyanFocus)
				]
			]
		];
}

TSharedRef<SWidget> SMobaArenaMenu::BuildKeycapHint(const FString& KeyText, const FString& LabelText)
{
	const FSlateBrush* WhiteBrush = FCoreStyle::Get().GetBrush(TEXT("GenericWhiteBox"));

	return SNew(SHorizontalBox)
		+ SHorizontalBox::Slot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		.Padding(0.0f, 0.0f, 5.0f, 0.0f)
		[
			SNew(SBorder)
			.BorderImage(WhiteBrush)
			.BorderBackgroundColor(ColBorderIdle)
			.Padding(FMargin(1.0f))
			[
				SNew(SBorder)
				.BorderImage(WhiteBrush)
				.BorderBackgroundColor(ColWellNormal)
				.Padding(FMargin(6.0f, 2.0f))
				[
					SNew(STextBlock)
					.Text(FText::FromString(KeyText))
					.Font(FCoreStyle::GetDefaultFontStyle("Bold", 9))
					.ColorAndOpacity(ColTextPrimary)
				]
			]
		]
		+ SHorizontalBox::Slot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		[
			SNew(STextBlock)
			.Text(FText::FromString(LabelText))
			.Font(FCoreStyle::GetDefaultFontStyle("Regular", 9))
			.ColorAndOpacity(ColTextSecondary)
		];
}

FReply SMobaArenaMenu::OnPreviewKeyDown(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent)
{
	const FKey Key = InKeyEvent.GetKey();

	if ((InKeyEvent.IsCommandDown() && Key == EKeys::Q) || (InKeyEvent.IsAltDown() && Key == EKeys::F4))
	{
		if (!InKeyEvent.IsRepeat())
		{
			OnQuitDelegate.ExecuteIfBound();
		}
		return FReply::Handled();
	}

	if (Key == EKeys::Escape)
	{
		if (InKeyEvent.IsRepeat())
		{
			return FReply::Handled();
		}
		OnEscapeDelegate.ExecuteIfBound();
		return FReply::Handled();
	}

	return SCompoundWidget::OnPreviewKeyDown(MyGeometry, InKeyEvent);
}

FReply SMobaArenaMenu::OnKeyDown(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent)
{
	const FKey Key = InKeyEvent.GetKey();
	if (Key == EKeys::Enter || Key == EKeys::Virtual_Accept)
	{
		if (InKeyEvent.IsRepeat())
		{
			return FReply::Handled();
		}
		if (!IsConnectingAttr.Get(false) && !IsConnectedAttr.Get(false))
		{
			return HandleConnectClicked();
		}
	}

	return SCompoundWidget::OnKeyDown(MyGeometry, InKeyEvent);
}

void SMobaArenaMenu::AddReferencedObjects(FReferenceCollector& Collector)
{
	Collector.AddReferencedObject(CrestTexture);
	Collector.AddReferencedObject(TacticalMapTexture);
	Collector.AddReferencedObject(ButtonGradientTexture);
	Collector.AddReferencedObject(AzureBadgeTexture);
	Collector.AddReferencedObject(CrimsonBadgeTexture);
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

void SMobaArenaMenu::HandleInputCommitted(const FText& NewText, ETextCommit::Type CommitType)
{
	if (CommitType == ETextCommit::OnEnter && !IsConnectingAttr.Get(false) && !IsConnectedAttr.Get(false))
	{
		HandleConnectClicked();
	}
}

FReply SMobaArenaMenu::HandleConnectClicked()
{
	if (IsConnectingAttr.Get(false))
	{
		return FReply::Handled();
	}

	const FString Server = ServerInput.IsValid()
		? ServerInput->GetText().ToString().TrimStartAndEnd()
		: FString();

	FString Name = NameInput.IsValid()
		? NameInput->GetText().ToString().TrimStartAndEnd()
		: TEXT("Archmage");
	if (Name.IsEmpty())
	{
		Name = TEXT("Archmage");
	}

	if (BotsInput.IsValid())
	{
		const FString BotsRaw = BotsInput->GetText().ToString().TrimStartAndEnd();
		if (!BotsRaw.IsEmpty())
		{
			SelectedBotCount = FMath::Clamp(FCString::Atoi(*BotsRaw), 0, 9);
		}
	}

	OnConnectDelegate.ExecuteIfBound(Server, Name, SelectedBotCount);
	return FReply::Handled();
}

FReply SMobaArenaMenu::HandleCancelConnectClicked()
{
	OnCancelConnectDelegate.ExecuteIfBound();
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
