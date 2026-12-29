#include "MobaArenaVisuals.h"
#include "Components/SceneComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInterface.h"
#include "PopgunClientComponent.h"
#include "UObject/ConstructorHelpers.h"

namespace
{
	constexpr int32 MobaKindHero = 0;
	constexpr int32 MobaKindMinion = 1;
	constexpr int32 MobaKindTower = 2;
	constexpr int32 MobaKindCore = 3;

	constexpr int32 MobaFlagStunned = 1;
	constexpr int32 MobaFlagDead = 16;

	FLinearColor GetTeamPrimaryColor(int32 Team)
	{
		return Team == 1
			? FLinearColor(0.14f, 0.56f, 0.96f)
			: FLinearColor(0.92f, 0.22f, 0.20f);
	}

	FLinearColor GetTeamAccentColor(int32 Team)
	{
		return Team == 1
			? FLinearColor(0.28f, 0.90f, 1.0f)
			: FLinearColor(1.0f, 0.45f, 0.16f);
	}
}

// ============================================================================
// AMobaUnitActor
// ============================================================================

AMobaUnitActor::AMobaUnitActor()
{
	PrimaryActorTick.bCanEverTick = true;

	Root = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
	SetRootComponent(Root);

	VisualRoot = CreateDefaultSubobject<USceneComponent>(TEXT("VisualRoot"));
	VisualRoot->SetupAttachment(Root);

	static ConstructorHelpers::FObjectFinder<UStaticMesh> CubeFinder(TEXT("/Engine/BasicShapes/Cube.Cube"));
	if (CubeFinder.Succeeded())
	{
		CubeMesh = CubeFinder.Object;
	}

	static ConstructorHelpers::FObjectFinder<UStaticMesh> CylinderFinder(TEXT("/Engine/BasicShapes/Cylinder.Cylinder"));
	if (CylinderFinder.Succeeded())
	{
		CylinderMesh = CylinderFinder.Object;
	}

	static ConstructorHelpers::FObjectFinder<UStaticMesh> SphereFinder(TEXT("/Engine/BasicShapes/Sphere.Sphere"));
	if (SphereFinder.Succeeded())
	{
		SphereMesh = SphereFinder.Object;
	}

	static ConstructorHelpers::FObjectFinder<UStaticMesh> ConeFinder(TEXT("/Engine/BasicShapes/Cone.Cone"));
	if (ConeFinder.Succeeded())
	{
		ConeMesh = ConeFinder.Object;
	}

	static ConstructorHelpers::FObjectFinder<UMaterialInterface> BasicMatFinder(TEXT("/Engine/BasicShapes/BasicShapeMaterial.BasicShapeMaterial"));
	if (BasicMatFinder.Succeeded())
	{
		BasicMaterial = BasicMatFinder.Object;
	}
}

UStaticMeshComponent* AMobaUnitActor::AddPart(
	USceneComponent* Parent,
	UStaticMesh* Mesh,
	const FLinearColor& Color,
	const FVector& RelLoc,
	const FRotator& RelRot,
	const FVector& RelScale)
{
	if (!Mesh || !Parent)
	{
		return nullptr;
	}

	UStaticMeshComponent* Comp = NewObject<UStaticMeshComponent>(this);
	Comp->SetStaticMesh(Mesh);
	Comp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	Comp->SetCastShadow(false);
	Comp->SetRelativeLocation(RelLoc);
	Comp->SetRelativeRotation(RelRot);
	Comp->SetRelativeScale3D(RelScale);
	Comp->SetupAttachment(Parent);
	Comp->RegisterComponent();

	if (BasicMaterial)
	{
		UMaterialInstanceDynamic* Mid = UMaterialInstanceDynamic::Create(BasicMaterial, this);
		if (Mid)
		{
			Mid->SetVectorParameterValue(TEXT("Color"), Color);
			Comp->SetMaterial(0, Mid);
			ColoredParts.Add({ Mid, Color });
		}
	}

	return Comp;
}

void AMobaUnitActor::Configure(int32 InUnitKind, int32 InTeam, bool bInIsLocal)
{
	if (bConfigured)
	{
		return;
	}
	bConfigured = true;
	UnitKind = InUnitKind;
	Team = InTeam;
	bIsLocal = bInIsLocal;

	switch (UnitKind)
	{
	case MobaKindHero:
		BuildHeroVisuals();
		break;
	case MobaKindMinion:
		BuildMinionVisuals();
		break;
	case MobaKindTower:
		BuildTowerVisuals();
		break;
	case MobaKindCore:
		BuildCoreVisuals();
		break;
	default:
		BuildMinionVisuals();
		break;
	}
}

void AMobaUnitActor::BuildHeroVisuals()
{
	const FLinearColor Primary = GetTeamPrimaryColor(Team);
	const FLinearColor Accent = GetTeamAccentColor(Team);
	const FLinearColor RingColor = bIsLocal
		? FLinearColor(0.98f, 0.84f, 0.24f)
		: (Team == 1 ? FLinearColor(0.22f, 0.85f, 1.0f) : FLinearColor(1.0f, 0.25f, 0.22f));

	// Selection ring on ground
	AddPart(VisualRoot, CylinderMesh, RingColor, FVector(0.0f, 0.0f, 8.0f), FRotator::ZeroRotator, FVector(2.15f, 2.15f, 0.05f));
	AddPart(VisualRoot, CylinderMesh, FLinearColor(0.08f, 0.11f, 0.16f), FVector(0.0f, 0.0f, 10.0f), FRotator::ZeroRotator, FVector(1.80f, 1.80f, 0.05f));

	// Tapered mage robe
	AddPart(VisualRoot, ConeMesh, Primary * 0.72f, FVector(0.0f, 0.0f, 85.0f), FRotator::ZeroRotator, FVector(1.15f, 1.15f, 1.65f));
	// Armored torso
	AddPart(VisualRoot, CylinderMesh, Primary, FVector(0.0f, 0.0f, 130.0f), FRotator::ZeroRotator, FVector(0.75f, 0.75f, 0.85f));
	// Shoulders / pauldrons
	AddPart(VisualRoot, SphereMesh, Accent * 0.85f, FVector(0.0f, 52.0f, 155.0f), FRotator::ZeroRotator, FVector(0.45f, 0.45f, 0.40f));
	AddPart(VisualRoot, SphereMesh, Accent * 0.85f, FVector(0.0f, -52.0f, 155.0f), FRotator::ZeroRotator, FVector(0.45f, 0.45f, 0.40f));
	// Hooded head + visor glow
	AddPart(VisualRoot, SphereMesh, FLinearColor(0.18f, 0.20f, 0.28f), FVector(0.0f, 0.0f, 195.0f), FRotator::ZeroRotator, FVector(0.62f, 0.62f, 0.68f));
	AddPart(VisualRoot, SphereMesh, Accent, FVector(28.0f, 0.0f, 194.0f), FRotator::ZeroRotator, FVector(0.26f, 0.34f, 0.16f));

	// Angled arcane staff + glowing staff crystal
	AddPart(VisualRoot, CylinderMesh, FLinearColor(0.42f, 0.30f, 0.16f), FVector(34.0f, 58.0f, 140.0f), FRotator(14.0f, 0.0f, -8.0f), FVector(0.12f, 0.12f, 2.2f));
	UStaticMeshComponent* StaffOrb = AddPart(VisualRoot, SphereMesh, Accent * 1.4f, FVector(58.0f, 64.0f, 250.0f), FRotator::ZeroRotator, FVector(0.45f, 0.45f, 0.45f));
	if (StaffOrb && ColoredParts.Num() > 0)
	{
		FloatingOrb = StaffOrb;
		AccentMid = ColoredParts.Last().Mid;
		AccentBaseColor = Accent * 1.4f;
	}
}

void AMobaUnitActor::BuildMinionVisuals()
{
	const FLinearColor Primary = GetTeamPrimaryColor(Team);
	const FLinearColor Accent = GetTeamAccentColor(Team);

	// Ground indicator disk
	AddPart(VisualRoot, CylinderMesh, Primary * 0.65f, FVector(0.0f, 0.0f, 6.0f), FRotator::ZeroRotator, FVector(1.05f, 1.05f, 0.04f));
	// Armored construct torso
	AddPart(VisualRoot, CylinderMesh, Primary * 0.88f, FVector(0.0f, 0.0f, 62.0f), FRotator::ZeroRotator, FVector(0.62f, 0.62f, 1.05f));
	// Helm
	AddPart(VisualRoot, SphereMesh, FLinearColor(0.24f, 0.26f, 0.32f), FVector(0.0f, 0.0f, 122.0f), FRotator::ZeroRotator, FVector(0.50f, 0.50f, 0.50f));
	// Glowing visor
	UStaticMeshComponent* Visor = AddPart(VisualRoot, CubeMesh, Accent, FVector(22.0f, 0.0f, 122.0f), FRotator::ZeroRotator, FVector(0.18f, 0.34f, 0.14f));
	if (Visor && ColoredParts.Num() > 0)
	{
		AccentMid = ColoredParts.Last().Mid;
		AccentBaseColor = Accent;
	}
	// Shield on left side
	AddPart(VisualRoot, CubeMesh, FLinearColor(0.46f, 0.48f, 0.54f), FVector(18.0f, -38.0f, 70.0f), FRotator(0.0f, 20.0f, 0.0f), FVector(0.16f, 0.55f, 0.72f));
}

void AMobaUnitActor::BuildTowerVisuals()
{
	const FLinearColor Primary = GetTeamPrimaryColor(Team);
	const FLinearColor Accent = GetTeamAccentColor(Team);
	const FLinearColor Stone(0.32f, 0.34f, 0.40f);

	// Faint ground danger ring matching authoritative hero center aggro distance
	// (tower_range 12.0m + Hero radius 0.6m = 12.6m = 1260cm radius -> 2520cm diameter -> scale 25.2 on 100cm cylinder)
	AddPart(VisualRoot, CylinderMesh, Primary * 0.32f, FVector(0.0f, 0.0f, 4.0f), FRotator::ZeroRotator, FVector(25.2f, 25.2f, 0.02f));
	AddPart(VisualRoot, CylinderMesh, FLinearColor(0.10f, 0.22f, 0.14f), FVector(0.0f, 0.0f, 5.0f), FRotator::ZeroRotator, FVector(24.85f, 24.85f, 0.02f));

	// Stepped stone pedestal
	AddPart(VisualRoot, CylinderMesh, Stone * 0.75f, FVector(0.0f, 0.0f, 30.0f), FRotator::ZeroRotator, FVector(3.4f, 3.4f, 0.6f));
	AddPart(VisualRoot, CylinderMesh, Stone, FVector(0.0f, 0.0f, 75.0f), FRotator::ZeroRotator, FVector(2.6f, 2.6f, 0.5f));
	// Tall runic pillar
	AddPart(VisualRoot, CylinderMesh, Stone * 1.15f, FVector(0.0f, 0.0f, 215.0f), FRotator::ZeroRotator, FVector(1.55f, 1.55f, 2.6f));
	// Team-colored rune band
	AddPart(VisualRoot, CylinderMesh, Primary, FVector(0.0f, 0.0f, 290.0f), FRotator::ZeroRotator, FVector(1.85f, 1.85f, 0.35f));
	// Crown prongs
	AddPart(VisualRoot, ConeMesh, Stone * 1.1f, FVector(0.0f, 0.0f, 345.0f), FRotator(180.0f, 0.0f, 0.0f), FVector(1.9f, 1.9f, 0.9f));

	// Floating rotating crystal orb at Z = 420 cm
	UStaticMeshComponent* Orb = AddPart(VisualRoot, CubeMesh, Accent * 1.4f, FVector(0.0f, 0.0f, 420.0f), FRotator(35.0f, 45.0f, 25.0f), FVector(1.05f, 1.05f, 1.05f));
	if (Orb && ColoredParts.Num() > 0)
	{
		FloatingOrb = Orb;
		AccentMid = ColoredParts.Last().Mid;
		AccentBaseColor = Accent * 1.4f;
	}
}

void AMobaUnitActor::BuildCoreVisuals()
{
	const FLinearColor Primary = GetTeamPrimaryColor(Team);
	const FLinearColor Accent = GetTeamAccentColor(Team);
	const FLinearColor AltarStone = Team == 1
		? FLinearColor(0.36f, 0.44f, 0.56f)
		: FLinearColor(0.28f, 0.18f, 0.22f);

	// Grand stepped altar
	AddPart(VisualRoot, CylinderMesh, AltarStone * 0.78f, FVector(0.0f, 0.0f, 35.0f), FRotator::ZeroRotator, FVector(5.2f, 5.2f, 0.7f));
	AddPart(VisualRoot, CylinderMesh, AltarStone, FVector(0.0f, 0.0f, 85.0f), FRotator::ZeroRotator, FVector(3.9f, 3.9f, 0.5f));
	AddPart(VisualRoot, CylinderMesh, Primary, FVector(0.0f, 0.0f, 118.0f), FRotator::ZeroRotator, FVector(3.2f, 3.2f, 0.18f));

	// Large levitating rotating crystal core
	UStaticMeshComponent* Crystal = AddPart(VisualRoot, CubeMesh, Accent * 1.5f, FVector(0.0f, 0.0f, 320.0f), FRotator(45.0f, 45.0f, 0.0f), FVector(2.1f, 2.1f, 2.6f));
	if (Crystal && ColoredParts.Num() > 0)
	{
		FloatingOrb = Crystal;
		AccentMid = ColoredParts.Last().Mid;
		AccentBaseColor = Accent * 1.5f;
	}

	// Two tilted orbiting rune rings
	OrbitRingA = AddPart(VisualRoot, CylinderMesh, Primary * 1.15f, FVector(0.0f, 0.0f, 315.0f), FRotator(28.0f, 0.0f, 15.0f), FVector(4.4f, 4.4f, 0.12f));
	OrbitRingB = AddPart(VisualRoot, CylinderMesh, Accent * 0.95f, FVector(0.0f, 0.0f, 315.0f), FRotator(-32.0f, 45.0f, -20.0f), FVector(3.7f, 3.7f, 0.10f));
}

void AMobaUnitActor::ApplySnapshot(const FPopgunEntity& Entity, const FVector& TargetLocationCm, bool bSnapImmediate)
{
	CurrentHp = FMath::RoundToInt(Entity.Hp);
	CurrentMana = FMath::RoundToInt(Entity.Shield);
	StatusFlags = Entity.Weapon;
	UnitLevel = FMath::Max(1, UPopgunClientComponent::UnpackMobaUnitLevel(Entity.Character));
	LastShotSeq = static_cast<uint32>(FMath::Max(0, Entity.ShotSeq));

	TargetLocation = TargetLocationCm;
	TargetRotation = FRotator(0.0f, Entity.Rotation.Yaw, 0.0f);

	const float JumpDist = FVector::Dist(GetActorLocation(), TargetLocation);
	if (bSnapImmediate || JumpDist > 1200.0f)
	{
		SetActorLocationAndRotation(TargetLocation, TargetRotation);
	}

	const bool bDead = !Entity.bAlive || (StatusFlags & MobaFlagDead) != 0 || CurrentHp <= 0;
	if (VisualRoot)
	{
		VisualRoot->SetVisibility(!bDead, true);
	}
}

void AMobaUnitActor::TriggerActionPulse(const FLinearColor& PulseColor)
{
	PulseTimeRemaining = 0.35f;
	ActivePulseColor = PulseColor;
}

void AMobaUnitActor::SetFogDimmed(bool bInDimmed)
{
	if (bFogDimmed == bInDimmed)
	{
		return;
	}
	bFogDimmed = bInDimmed;
	RefreshMaterialTint();
}

void AMobaUnitActor::RefreshMaterialTint()
{
	const float Scale = bFogDimmed ? 0.38f : 1.0f;
	for (const FColoredPart& Part : ColoredParts)
	{
		if (UMaterialInstanceDynamic* Mid = Part.Mid.Get())
		{
			Mid->SetVectorParameterValue(TEXT("Color"), Part.BaseColor * Scale);
		}
	}
}

FVector AMobaUnitActor::GetCrystalWorldLocation() const
{
	if (FloatingOrb)
	{
		return FloatingOrb->GetComponentLocation();
	}
	return GetActorLocation() + FVector(0.0f, 0.0f, 220.0f);
}

void AMobaUnitActor::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);
	AnimTime += DeltaSeconds;

	// Smooth snapshot interpolation
	const FVector CurLoc = GetActorLocation();
	const FVector NewLoc = FMath::VInterpTo(CurLoc, TargetLocation, DeltaSeconds, 14.0f);
	const FRotator NewRot = FMath::RInterpTo(GetActorRotation(), TargetRotation, DeltaSeconds, 12.0f);
	SetActorLocationAndRotation(NewLoc, NewRot);

	// Animate floating tower/core crystals and core rings
	if (UnitKind == MobaKindTower && FloatingOrb)
	{
		FRotator Rot = FloatingOrb->GetRelativeRotation();
		Rot.Yaw += DeltaSeconds * 65.0f;
		FloatingOrb->SetRelativeRotation(Rot);
		FVector Loc = FloatingOrb->GetRelativeLocation();
		Loc.Z = 420.0f + FMath::Sin(AnimTime * 2.5f) * 18.0f;
		FloatingOrb->SetRelativeLocation(Loc);
	}
	else if (UnitKind == MobaKindCore)
	{
		if (FloatingOrb)
		{
			FRotator Rot = FloatingOrb->GetRelativeRotation();
			Rot.Yaw += DeltaSeconds * 48.0f;
			FloatingOrb->SetRelativeRotation(Rot);
			FVector Loc = FloatingOrb->GetRelativeLocation();
			Loc.Z = 320.0f + FMath::Sin(AnimTime * 2.0f) * 24.0f;
			FloatingOrb->SetRelativeLocation(Loc);
		}
		if (OrbitRingA)
		{
			FRotator Rot = OrbitRingA->GetRelativeRotation();
			Rot.Yaw += DeltaSeconds * 55.0f;
			OrbitRingA->SetRelativeRotation(Rot);
		}
		if (OrbitRingB)
		{
			FRotator Rot = OrbitRingB->GetRelativeRotation();
			Rot.Yaw -= DeltaSeconds * 70.0f;
			OrbitRingB->SetRelativeRotation(Rot);
		}
	}

	// Pulse staff/crystal accent when casting or stunned
	if (UMaterialInstanceDynamic* Mid = AccentMid.Get())
	{
		if (PulseTimeRemaining > 0.0f)
		{
			PulseTimeRemaining = FMath::Max(0.0f, PulseTimeRemaining - DeltaSeconds);
			const float Alpha = PulseTimeRemaining / 0.35f;
			const FLinearColor Blended = FMath::Lerp(AccentBaseColor, ActivePulseColor * 2.2f, Alpha);
			Mid->SetVectorParameterValue(TEXT("Color"), bFogDimmed ? Blended * 0.38f : Blended);
		}
		else if ((StatusFlags & MobaFlagStunned) != 0)
		{
			const float Blink = 0.5f + 0.5f * FMath::Sin(AnimTime * 16.0f);
			Mid->SetVectorParameterValue(TEXT("Color"), FMath::Lerp(AccentBaseColor, FLinearColor(1.0f, 0.92f, 0.25f) * 1.8f, Blink));
		}
	}
}

// ============================================================================
// AMobaVfxActor
// ============================================================================

AMobaVfxActor::AMobaVfxActor()
{
	PrimaryActorTick.bCanEverTick = true;

	Root = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
	SetRootComponent(Root);

	PrimaryMesh = CreateDefaultSubobject<UStaticMeshComponent>(TEXT("PrimaryMesh"));
	PrimaryMesh->SetupAttachment(Root);
	PrimaryMesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	PrimaryMesh->SetCastShadow(false);

	SecondaryMesh = CreateDefaultSubobject<UStaticMeshComponent>(TEXT("SecondaryMesh"));
	SecondaryMesh->SetupAttachment(Root);
	SecondaryMesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	SecondaryMesh->SetCastShadow(false);

	static ConstructorHelpers::FObjectFinder<UStaticMesh> CylinderFinder(TEXT("/Engine/BasicShapes/Cylinder.Cylinder"));
	if (CylinderFinder.Succeeded())
	{
		CylinderMesh = CylinderFinder.Object;
	}

	static ConstructorHelpers::FObjectFinder<UStaticMesh> SphereFinder(TEXT("/Engine/BasicShapes/Sphere.Sphere"));
	if (SphereFinder.Succeeded())
	{
		SphereMesh = SphereFinder.Object;
	}

	static ConstructorHelpers::FObjectFinder<UMaterialInterface> BasicMatFinder(TEXT("/Engine/BasicShapes/BasicShapeMaterial.BasicShapeMaterial"));
	if (BasicMatFinder.Succeeded())
	{
		BasicMaterial = BasicMatFinder.Object;
	}
}

void AMobaVfxActor::InitClickRing(const FVector& WorldPosCm, const FLinearColor& Color)
{
	Mode = EVfxMode::ClickRing;
	Elapsed = 0.0f;
	Lifetime = 0.42f;
	BaseRadiusCm = 115.0f;

	SetActorLocation(FVector(WorldPosCm.X, WorldPosCm.Y, 12.0f));
	if (CylinderMesh)
	{
		PrimaryMesh->SetStaticMesh(CylinderMesh);
		SecondaryMesh->SetStaticMesh(CylinderMesh);
	}
	if (BasicMaterial)
	{
		if (UMaterialInstanceDynamic* Mid = UMaterialInstanceDynamic::Create(BasicMaterial, this))
		{
			Mid->SetVectorParameterValue(TEXT("Color"), Color);
			PrimaryMesh->SetMaterial(0, Mid);
		}
		if (UMaterialInstanceDynamic* MidInner = UMaterialInstanceDynamic::Create(BasicMaterial, this))
		{
			MidInner->SetVectorParameterValue(TEXT("Color"), FLinearColor(0.08f, 0.22f, 0.14f));
			SecondaryMesh->SetMaterial(0, MidInner);
		}
	}
	SecondaryMesh->SetRelativeLocation(FVector(0.0f, 0.0f, 1.0f));
	SecondaryMesh->SetVisibility(true);
}

void AMobaVfxActor::InitSpellBurst(const FVector& WorldPosCm, float RadiusCm, const FLinearColor& Color, float DurationSec)
{
	Mode = EVfxMode::SpellBurst;
	Elapsed = 0.0f;
	Lifetime = FMath::Max(0.15f, DurationSec);
	BaseRadiusCm = FMath::Max(60.0f, RadiusCm);

	SetActorLocation(FVector(WorldPosCm.X, WorldPosCm.Y, 22.0f));
	if (CylinderMesh)
	{
		PrimaryMesh->SetStaticMesh(CylinderMesh);
	}
	if (SphereMesh)
	{
		SecondaryMesh->SetStaticMesh(SphereMesh);
	}
	if (BasicMaterial)
	{
		if (UMaterialInstanceDynamic* Mid = UMaterialInstanceDynamic::Create(BasicMaterial, this))
		{
			Mid->SetVectorParameterValue(TEXT("Color"), Color * 1.4f);
			PrimaryMesh->SetMaterial(0, Mid);
		}
		if (UMaterialInstanceDynamic* MidCore = UMaterialInstanceDynamic::Create(BasicMaterial, this))
		{
			MidCore->SetVectorParameterValue(TEXT("Color"), FLinearColor::White * 1.5f);
			SecondaryMesh->SetMaterial(0, MidCore);
		}
	}
	SecondaryMesh->SetRelativeLocation(FVector(0.0f, 0.0f, 65.0f));
	SecondaryMesh->SetVisibility(true);
}

void AMobaVfxActor::InitBeam(const FVector& StartCm, const FVector& EndCm, const FLinearColor& Color, float ThicknessCm, float DurationSec)
{
	Mode = EVfxMode::Beam;
	Elapsed = 0.0f;
	Lifetime = FMath::Max(0.08f, DurationSec);

	const FVector MidPoint = (StartCm + EndCm) * 0.5f;
	const FVector Delta = EndCm - StartCm;
	const float LengthCm = FMath::Max(10.0f, Delta.Size());
	const FQuat AlignZ = FQuat::FindBetweenNormals(FVector::UpVector, Delta.GetSafeNormal());

	SetActorLocationAndRotation(MidPoint, AlignZ.Rotator());
	if (CylinderMesh)
	{
		PrimaryMesh->SetStaticMesh(CylinderMesh);
	}
	if (BasicMaterial)
	{
		if (UMaterialInstanceDynamic* Mid = UMaterialInstanceDynamic::Create(BasicMaterial, this))
		{
			Mid->SetVectorParameterValue(TEXT("Color"), Color * 1.8f);
			PrimaryMesh->SetMaterial(0, Mid);
		}
	}
	const float ScaleXY = FMath::Max(0.08f, ThicknessCm / 100.0f);
	PrimaryMesh->SetRelativeScale3D(FVector(ScaleXY, ScaleXY, LengthCm / 100.0f));
	SecondaryMesh->SetVisibility(false);
}

void AMobaVfxActor::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);
	Elapsed += DeltaSeconds;
	if (Elapsed >= Lifetime)
	{
		Destroy();
		return;
	}

	const float T = FMath::Clamp(Elapsed / Lifetime, 0.0f, 1.0f);

	if (Mode == EVfxMode::ClickRing)
	{
		const float RadiusScale = (BaseRadiusCm * (1.0f - 0.55f * T)) / 50.0f;
		PrimaryMesh->SetRelativeScale3D(FVector(RadiusScale, RadiusScale, 0.04f));
		SecondaryMesh->SetRelativeScale3D(FVector(RadiusScale * 0.78f, RadiusScale * 0.78f, 0.04f));
	}
	else if (Mode == EVfxMode::SpellBurst)
	{
		const float Grow = FMath::InterpEaseOut(0.25f, 1.05f, T, 2.0f);
		const float RingScale = (BaseRadiusCm * Grow) / 50.0f;
		PrimaryMesh->SetRelativeScale3D(FVector(RingScale, RingScale, 0.08f * (1.0f - T * 0.6f)));
		const float CoreScale = (BaseRadiusCm * 0.35f * (1.0f - T)) / 50.0f;
		SecondaryMesh->SetRelativeScale3D(FVector(CoreScale, CoreScale, CoreScale));
	}
}

// ============================================================================
// AMobaTargetingActor
// ============================================================================

AMobaTargetingActor::AMobaTargetingActor()
{
	PrimaryActorTick.bCanEverTick = false;

	Root = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
	SetRootComponent(Root);

	RangeRingMesh = CreateDefaultSubobject<UStaticMeshComponent>(TEXT("RangeRingMesh"));
	RangeRingMesh->SetupAttachment(Root);
	RangeRingMesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	RangeRingMesh->SetCastShadow(false);

	AoeRingMesh = CreateDefaultSubobject<UStaticMeshComponent>(TEXT("AoeRingMesh"));
	AoeRingMesh->SetupAttachment(Root);
	AoeRingMesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	AoeRingMesh->SetCastShadow(false);

	AoeCenterDot = CreateDefaultSubobject<UStaticMeshComponent>(TEXT("AoeCenterDot"));
	AoeCenterDot->SetupAttachment(Root);
	AoeCenterDot->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	AoeCenterDot->SetCastShadow(false);

	static ConstructorHelpers::FObjectFinder<UStaticMesh> CylinderFinder(TEXT("/Engine/BasicShapes/Cylinder.Cylinder"));
	static ConstructorHelpers::FObjectFinder<UMaterialInterface> BasicMatFinder(TEXT("/Engine/BasicShapes/BasicShapeMaterial.BasicShapeMaterial"));

	if (CylinderFinder.Succeeded())
	{
		RangeRingMesh->SetStaticMesh(CylinderFinder.Object);
		AoeRingMesh->SetStaticMesh(CylinderFinder.Object);
		AoeCenterDot->SetStaticMesh(CylinderFinder.Object);
	}

	if (BasicMatFinder.Succeeded())
	{
		RangeMid = UMaterialInstanceDynamic::Create(BasicMatFinder.Object, this);
		AoeMid = UMaterialInstanceDynamic::Create(BasicMatFinder.Object, this);
		if (RangeMid)
		{
			RangeRingMesh->SetMaterial(0, RangeMid);
		}
		if (AoeMid)
		{
			AoeRingMesh->SetMaterial(0, AoeMid);
			AoeCenterDot->SetMaterial(0, AoeMid);
		}
	}

	SetActorHiddenInGame(true);
}

FVector AMobaTargetingActor::ClampTargetToRange(const FVector& CasterPosCm, const FVector& CursorPosCm, float RangeCm)
{
	FVector Delta = CursorPosCm - CasterPosCm;
	Delta.Z = 0.0f;
	const float Dist = Delta.Size();
	return (Dist > RangeCm && Dist > 1.0f)
		? (CasterPosCm + Delta * (RangeCm / Dist))
		: CursorPosCm;
}

void AMobaTargetingActor::UpdateReticle(
	bool bVisible,
	const FVector& CasterPosCm,
	const FVector& CursorPosCm,
	float RangeCm,
	float AoeRadiusCm,
	const FLinearColor& AccentColor)
{
	SetActorHiddenInGame(!bVisible);
	if (!bVisible)
	{
		return;
	}

	const float RangeScale = FMath::Max(1.0f, RangeCm / 50.0f);
	RangeRingMesh->SetWorldLocation(FVector(CasterPosCm.X, CasterPosCm.Y, 10.0f));
	RangeRingMesh->SetWorldScale3D(FVector(RangeScale, RangeScale, 0.02f));

	// Clamp AoE indicator to max cast range
	const FVector ClampedTarget = ClampTargetToRange(CasterPosCm, CursorPosCm, RangeCm);

	const float AoeScale = FMath::Max(1.5f, (AoeRadiusCm > 1.0f ? AoeRadiusCm : 140.0f) / 50.0f);
	AoeRingMesh->SetWorldLocation(FVector(ClampedTarget.X, ClampedTarget.Y, 15.0f));
	AoeRingMesh->SetWorldScale3D(FVector(AoeScale, AoeScale, 0.03f));

	AoeCenterDot->SetWorldLocation(FVector(ClampedTarget.X, ClampedTarget.Y, 18.0f));
	AoeCenterDot->SetWorldScale3D(FVector(0.6f, 0.6f, 0.05f));

	if (RangeMid)
	{
		RangeMid->SetVectorParameterValue(TEXT("Color"), AccentColor * 0.35f);
	}
	if (AoeMid)
	{
		AoeMid->SetVectorParameterValue(TEXT("Color"), AccentColor * 1.15f);
	}
}
