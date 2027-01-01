#include "PopgunBlueprintLibrary.h"

#include "PopgunClientComponent.h"
#include "PopgunNativeApi.h"

THIRD_PARTY_INCLUDES_START
#include "popgun_coords_math.h"
THIRD_PARTY_INCLUDES_END

bool UPopgunBlueprintLibrary::IsNativeLibraryLoaded()
{
	return FPopgunNativeApi::Get().IsLoaded();
}

FVector UPopgunBlueprintLibrary::ServerToUnrealPositionCm(FVector ServerPositionM)
{
	const PopgunVec3d Pos = popgun_server_to_ue_pos_cm(
		static_cast<float>(ServerPositionM.X),
		static_cast<float>(ServerPositionM.Y),
		static_cast<float>(ServerPositionM.Z)
	);
	return FVector(Pos.x, Pos.y, Pos.z);
}

FVector UPopgunBlueprintLibrary::UnrealToServerPositionM(FVector UnrealPositionCm)
{
	const PopgunVec3f Pos = popgun_ue_to_server_pos_m(
		UnrealPositionCm.X,
		UnrealPositionCm.Y,
		UnrealPositionCm.Z
	);
	return FVector(Pos.x, Pos.y, Pos.z);
}

FVector UPopgunBlueprintLibrary::ServerToUnrealDirection(FVector ServerDirection)
{
	const PopgunVec3d Dir = popgun_server_to_ue_dir(
		static_cast<float>(ServerDirection.X),
		static_cast<float>(ServerDirection.Y),
		static_cast<float>(ServerDirection.Z)
	);
	return FVector(Dir.x, Dir.y, Dir.z);
}

FVector UPopgunBlueprintLibrary::UnrealToServerDirection(FVector UnrealDirection)
{
	const PopgunVec3f Dir = popgun_ue_to_server_dir(
		UnrealDirection.X,
		UnrealDirection.Y,
		UnrealDirection.Z
	);
	return FVector(Dir.x, Dir.y, Dir.z);
}

FVector UPopgunBlueprintLibrary::UnrealDirectionToSpaceThrust(FVector UnrealDirection)
{
	const PopgunVec3f Thrust = popgun_ue_to_space_thrust(
		UnrealDirection.X,
		UnrealDirection.Y,
		UnrealDirection.Z
	);
	return FVector(Thrust.x, Thrust.y, Thrust.z);
}

FRotator UPopgunBlueprintLibrary::ServerAnglesToUnrealRotator(float YawRad, float PitchRad)
{
	const PopgunEulerDeg Angles = popgun_server_angles_to_ue_deg(YawRad, PitchRad);
	return FRotator(Angles.pitch_deg, Angles.yaw_deg, Angles.roll_deg);
}

TArray<FPopgunObstacle> UPopgunBlueprintLibrary::GetSpaceObstacles(const UPopgunClientComponent* Client)
{
	TArray<FPopgunObstacle> Result;
	const FPopgunNativeApi& Api = FPopgunNativeApi::Get();
	const PopgunClient* NativeClient = Client ? Client->GetNativeClient() : nullptr;
	if (NativeClient == nullptr || !Api.IsLoaded() || Api.space_obstacles == nullptr)
	{
		return Result;
	}

	const uint32 Total = Api.space_obstacles(NativeClient, nullptr, 0);
	if (Total == 0 || Total == UINT32_MAX)
	{
		return Result;
	}

	TArray<PopgunObstacle> RawObstacles;
	RawObstacles.SetNumZeroed(static_cast<int32>(Total));
	const uint32 Written = Api.space_obstacles(NativeClient, RawObstacles.GetData(), Total);
	if (Written == UINT32_MAX)
	{
		return Result;
	}
	Result.Reserve(static_cast<int32>(Written));

	for (uint32 Index = 0; Index < Written; ++Index)
	{
		const PopgunObstacle& Raw = RawObstacles[static_cast<int32>(Index)];
		const PopgunVec3d PosCm = popgun_server_to_ue_pos_cm(Raw.x, Raw.y, Raw.z);

		FPopgunObstacle Item;
		Item.PositionCm = FVector(PosCm.x, PosCm.y, PosCm.z);
		Item.RadiusCm = static_cast<float>(popgun_server_radius_to_ue_cm(Raw.radius));
		Item.Kind = static_cast<int32>(Raw.kind);
		Result.Add(Item);
	}

	return Result;
}
