#include "MobaArenaArt.h"
#include "Engine/Texture2D.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInterface.h"
#include "TextureResource.h"

namespace
{
	using C4 = FLinearColor; using V2 = FVector2D;
	constexpr float TwoPi = 6.28318530718f;
	FORCEINLINE float Sat(float V) { return FMath::Clamp(V, 0.f, 1.f); }
	FORCEINLINE float Sm(float A, float B, float X) { return FMath::SmoothStep(A, B, X); }
	FORCEINLINE float PowS(float V, float E) { return FMath::Pow(Sat(V), E); }
	FORCEINLINE float Abs(float V) { return FMath::Abs(V); }
	FORCEINLINE float Min(float A, float B) { return FMath::Min(A, B); }
	FORCEINLINE float Max(float A, float B) { return FMath::Max(A, B); }
	FORCEINLINE float Lerp(float A, float B, float T) { return FMath::Lerp(A, B, T); }
	FORCEINLINE float Sqrt(float V) { return FMath::Sqrt(V); }
	FORCEINLINE float Sin(float V) { return FMath::Sin(V); }
	FORCEINLINE float Cos(float V) { return FMath::Cos(V); }
	FORCEINLINE float Frac(float V) { return FMath::Frac(V); }
	FORCEINLINE float Atan2(float Y, float X) { return FMath::Atan2(Y, X); }
	FORCEINLINE float Dist(const V2& A, const V2& B) { return V2::Distance(A, B); }
	FORCEINLINE uint8 U8(float V) { return static_cast<uint8>(FMath::RoundToInt(Sat(V) * 255.f)); }
	FORCEINLINE FColor ToBgra(const C4& C) { return FColor(U8(C.R), U8(C.G), U8(C.B), U8(C.A)); }
	FORCEINLINE void Over(C4& D, const C4& S) { const float A = Sat(S.A), I = 1.f - A; D.R = S.R * A + D.R * I; D.G = S.G * A + D.G * I; D.B = S.B * A + D.B * I; D.A = A + D.A * I; }
	FORCEINLINE void Glow(C4& D, const C4& G, float K) { const float S = Max(0.f, K); D.R += G.R * S; D.G += G.G * S; D.B += G.B * S; D.A = Max(D.A, Sat(S)); }
	float DistSeg(const V2& P, const V2& A, const V2& B) { const V2 Ab = B - A; const float L2 = Ab.SizeSquared(); return Dist(P, A + Ab * ((L2 > KINDA_SMALL_NUMBER) ? Sat(V2::DotProduct(P - A, Ab) / L2) : 0.f)); }
	float Hash2(int32 X, int32 Y) { uint32 H = static_cast<uint32>(X * 374761393 + Y * 668265263); H = (H ^ (H >> 13)) * 1274126177u; return static_cast<float>((H ^ (H >> 16)) & 0xFFFFu) / 65535.f; }

	template <typename Func>
	UTexture2D* BuildTex(int32 Size, bool bSrgb, TextureAddress Addr, Func&& Eval)
	{
		Size = FMath::Max(Size, 16);
		TArray<FColor> Px; Px.SetNumUninitialized(Size * Size);
		const float Inv = 1.f / static_cast<float>(Size);
		for (int32 Y = 0; Y < Size; ++Y)
		{
			const float V = (Y + 0.5f) * Inv, Ny = V * 2.f - 1.f;
			for (int32 X = 0; X < Size; ++X) { const float U = (X + 0.5f) * Inv; Px[Y * Size + X] = Eval(U, V, U * 2.f - 1.f, Ny); }
		}
		return FMobaArenaArt::CreateBgraTexture(Size, Size, Px, bSrgb, Addr);
	}

	void ApplyIconFrame(const V2& P, float Aa, C4& Col, const C4& Rim)
	{
		const float Edge = Max(Abs(P.X), Abs(P.Y)), Vig = 1.f - 0.36f * Sm(0.35f, 1.05f, P.Size());
		Col.R *= Vig; Col.G *= Vig; Col.B *= Vig;
		Over(Col, { Rim.R, Rim.G, Rim.B, Sm(0.88f - Aa, 0.90f, Edge) * (1.f - Sm(0.95f, 0.97f + Aa, Edge)) * 0.65f });
		Over(Col, { 0.02f, 0.03f, 0.05f, Sm(0.95f, 0.99f, Edge) * 0.85f });
		Col.A = 1.f;
	}
}

UTexture2D* FMobaArenaArt::CreateBgraTexture(int32 Width, int32 Height, TArrayView<const FColor> Pixels, bool bSrgb, TextureAddress AddressMode)
{
	if (Width <= 0 || Height <= 0 || Pixels.Num() < Width * Height) return nullptr;
	UTexture2D* Tex = UTexture2D::CreateTransient(Width, Height, PF_B8G8R8A8);
	if (!Tex || !Tex->GetPlatformData() || Tex->GetPlatformData()->Mips.Num() == 0) return nullptr;
	Tex->NeverStream = true; Tex->SRGB = bSrgb; Tex->Filter = TF_Bilinear; Tex->AddressX = AddressMode; Tex->AddressY = AddressMode;
	FTexture2DMipMap& Mip = Tex->GetPlatformData()->Mips[0];
	void* Dest = Mip.BulkData.Lock(LOCK_READ_WRITE);
	if (!Dest) { Mip.BulkData.Unlock(); return nullptr; }
	FMemory::Memcpy(Dest, Pixels.GetData(), static_cast<SIZE_T>(Width) * Height * sizeof(FColor));
	Mip.BulkData.Unlock(); Tex->UpdateResource();
	return Tex;
}

UMaterialInstanceDynamic* FMobaArenaArt::CreateOpaqueMid(UObject* Outer, UMaterialInterface* BaseOpaqueMat, const FLinearColor& Color)
{
	if (!Outer || !BaseOpaqueMat) return nullptr;
	UMaterialInstanceDynamic* M = UMaterialInstanceDynamic::Create(BaseOpaqueMat, Outer);
	if (M) M->SetVectorParameterValue(TEXT("Color"), Color);
	return M;
}

UMaterialInstanceDynamic* FMobaArenaArt::CreateTranslucentMid(UObject* Outer, UMaterialInterface* BaseTranslucentMat, UTexture2D* Texture, const FLinearColor& TintColorAndOpacity)
{
	if (!Outer || !BaseTranslucentMat || !Texture) return nullptr;
	UMaterialInstanceDynamic* M = UMaterialInstanceDynamic::Create(BaseTranslucentMat, Outer);
	if (M) { M->SetTextureParameterValue(TEXT("SlateUI"), Texture); M->SetVectorParameterValue(TEXT("TintColorAndOpacity"), TintColorAndOpacity); M->SetScalarParameterValue(TEXT("OpacityFromTexture"), 1.f); }
	return M;
}

UTexture2D* FMobaArenaArt::CreateSolidWhiteTexture()
{
	TArray<FColor> Px; Px.Init(FColor(255, 255, 255, 255), 256);
	return CreateBgraTexture(16, 16, Px, true, TA_Clamp);
}

UTexture2D* FMobaArenaArt::CreateRadialGlowTexture(int32 Size)
{
	const int32 ClampedSize = FMath::Max(Size, 16);
	static TMap<int32, TWeakObjectPtr<UTexture2D>> Cache;
	if (IsInGameThread())
	{
		if (const TWeakObjectPtr<UTexture2D>* Found = Cache.Find(ClampedSize))
		{
			if (UTexture2D* Existing = Found->Get()) return Existing;
		}
	}
	UTexture2D* Tex = BuildTex(ClampedSize, true, TA_Clamp, [](float, float, float X, float Y) { const float R = Sqrt(X * X + Y * Y); return FColor(255, 255, 255, U8(PowS(1.f - R, 2.2f) + PowS(1.f - R * 2.15f, 2.f) * 0.45f)); });
	if (IsInGameThread() && Tex) Cache.Add(ClampedSize, Tex);
	return Tex;
}

UTexture2D* FMobaArenaArt::CreateHollowRingTexture(
	int32 Size, float InnerRadius, float OuterRadius, int32 DashCount, float InteriorAlpha, bool bCardinalTicks)
{
	using FRingKey = TTuple<int32, int32, int32, int32, int32, uint8>;
	const int32 ClampedSize = FMath::Max(Size, 32);
	const FRingKey Key = MakeTuple(
		ClampedSize,
		FMath::RoundToInt(InnerRadius * 10000.f),
		FMath::RoundToInt(OuterRadius * 10000.f),
		DashCount,
		FMath::RoundToInt(InteriorAlpha * 10000.f),
		static_cast<uint8>(bCardinalTicks ? 1 : 0));
	static TMap<FRingKey, TWeakObjectPtr<UTexture2D>> Cache;
	if (IsInGameThread())
	{
		if (const TWeakObjectPtr<UTexture2D>* Found = Cache.Find(Key))
		{
			if (UTexture2D* Existing = Found->Get()) return Existing;
		}
	}

	const float Aa = 2.2f / ClampedSize;
	UTexture2D* Tex = BuildTex(ClampedSize, true, TA_Clamp, [=](float, float, float Nx, float Ny)
	{
		const float R = Sqrt(Nx * Nx + Ny * Ny), Ang = Atan2(Ny, Nx);
		float Ring = Sm(InnerRadius - Aa, InnerRadius + Aa, R) * (1.f - Sm(OuterRadius - Aa, OuterRadius + Aa, R));
		if (DashCount > 0)
		{
			const float Ph = Frac(((Ang + PI) / TwoPi) * DashCount);
			Ring *= Sm(0.05f, 0.12f, Ph) * (1.f - Sm(0.68f, 0.75f, Ph));
		}
		const float Sub = Sm(InnerRadius - 0.052f - Aa, InnerRadius - 0.052f + Aa, R)
			* (1.f - Sm(InnerRadius - 0.032f - Aa, InnerRadius - 0.032f + Aa, R)) * 0.40f;
		const float Fill = (1.f - Sm(InnerRadius - Aa, InnerRadius + Aa, R))
			* InteriorAlpha * (0.35f + 0.65f * Sat(R / Max(InnerRadius, 0.05f)));
		float Ticks = 0.f;
		if (bCardinalTicks)
		{
			const float Sec = Abs(Frac((Ang + PI) / (TwoPi / 8.f) + 0.5f) - 0.5f);
			Ticks = (1.f - Sm(0.045f, 0.085f, Sec)) * Sm(InnerRadius - 0.095f, InnerRadius - 0.080f, R)
				* (1.f - Sm(OuterRadius + 0.005f, OuterRadius + 0.020f, R)) * 0.78f;
		}
		return FColor(255, 255, 255, U8(Max(Ring * 0.95f, Max(Sub, Max(Fill, Ticks)))));
	});
	if (IsInGameThread() && Tex) Cache.Add(Key, Tex);
	return Tex;
}

UTexture2D* FMobaArenaArt::CreateArcaneSealTexture(int32 Size)
{
	const float Aa = 2.4f / FMath::Max(Size, 64);
	auto Band = [Aa](float R, float R0, float R1) { return Sm(R0 - Aa, R0 + Aa, R) * (1.f - Sm(R1 - Aa, R1 + Aa, R)); };
	auto Poly = [Aa](const V2& P, int32 N, float Rad, float Rot, float W)
	{
		float D = 10.f;
		for (int32 i = 0; i < N; ++i)
		{
			const float A0 = Rot + TwoPi * i / N, A1 = Rot + TwoPi * (i + 1) / N;
			D = Min(D, DistSeg(P, { Cos(A0) * Rad, Sin(A0) * Rad }, { Cos(A1) * Rad, Sin(A1) * Rad }));
		}
		return 1.f - Sm(W - Aa, W + Aa, D);
	};

	return BuildTex(FMath::Max(Size, 64), true, TA_Clamp, [=](float, float, float Nx, float Ny)
	{
		const V2 P(Nx, Ny);
		const float R = P.Size();
		float M = Max(Band(R, 0.91f, 0.96f) * 0.95f, Max(Band(R, 0.79f, 0.825f) * 0.88f, Band(R, 0.44f, 0.47f) * 0.82f));
		M = Max(M, Max(Poly(P, 4, 0.805f, 0.f, 0.014f), Poly(P, 4, 0.805f, PI * 0.25f, 0.014f)) * 0.82f);
		M = Max(M, Max(Poly(P, 3, 0.455f, 0.f, 0.012f), Poly(P, 3, 0.455f, PI, 0.012f)) * 0.72f);
		for (int32 i = 0; i < 8; ++i)
		{
			const float A = TwoPi * i / 8.f, B = A + PI / 8.f;
			M = Max(M, (1.f - Sm(0.028f, 0.052f, Dist(P, { Cos(A) * 0.805f, Sin(A) * 0.805f }))) * 0.98f);
			M = Max(M, (1.f - Sm(0.018f, 0.036f, Dist(P, { Cos(B) * 0.87f, Sin(B) * 0.87f }))) * 0.85f);
		}
		return FColor(255, 247, 230, U8(Max(M, Max(PowS(1.f - R / 0.22f, 1.8f) * 0.72f, (1.f - Sm(0.80f, 0.92f, R)) * 0.08f))));
	});
}

UTexture2D* FMobaArenaArt::CreateCobblestoneTexture(int32 Size)
{
	return BuildTex(FMath::Max(Size, 32), true, TA_Wrap, [](float U, float V, float, float)
	{
		const float Wv = V * 6.f + 0.06f * Sin(U * TwoPi * 2.f), Lv = Frac(Wv);
		const int32 Rw = ((FMath::FloorToInt(Wv) % 6) + 6) % 6;
		const float Wu = U * 4.f + ((Rw & 1) ? 0.5f : 0.f) + 0.05f * Cos(V * TwoPi * 3.f), Lu = Frac(Wu);
		const int32 Cl = ((FMath::FloorToInt(Wu) % 4) + 4) % 4;
		const float Mr = Sm(0.035f, 0.085f, Min(Lu, 1.f - Lu)) * Sm(0.055f, 0.12f, Min(Lv, 1.f - Lv));
		const float Vl = Lerp(0.16f, Sat(0.70f + 0.24f * Hash2(Cl + 11, Rw + 29) + 0.05f * Sin(U * TwoPi * 12.f + V * TwoPi * 8.f) + Sm(0.06f, 0.18f, Lv) * 0.07f), Mr);
		return ToBgra({ Vl * 0.94f, Vl * 0.97f, Vl, Lerp(0.84f, 0.58f, Mr) });
	});
}

UTexture2D* FMobaArenaArt::CreateRiverCurrentTexture(int32 Size)
{
	return BuildTex(FMath::Max(Size, 32), true, TA_Wrap, [](float U, float V, float, float)
	{
		const float W1 = 0.5f + 0.5f * Sin(U * TwoPi * 3.f + Sin(V * TwoPi * 2.f) * 1.4f), W2 = 0.5f + 0.5f * Sin(U * TwoPi * 6.f - V * TwoPi * 4.f + 1.2f);
		const float E = Sat(W1 * 0.42f + W2 * 0.30f + PowS(0.5f + 0.5f * Sin(V * TwoPi * 5.f + Sin(U * TwoPi * 2.f) * 0.9f), 3.f) * 0.55f);
		return ToBgra({ Lerp(0.45f, 0.88f, E), Lerp(0.85f, 0.99f, E), 1.f, Lerp(0.16f, 0.85f, E) });
	});
}

UTexture2D* FMobaArenaArt::CreateChevronPathTexture(int32 Size)
{
	const float Aa = 2.5f / FMath::Max(Size, 32);
	return BuildTex(FMath::Max(Size, 32), true, TA_Wrap, [Aa](float U, float V, float, float)
	{
		const float Dy = Abs(V - 0.5f), Cu = Frac(U * 2.f);
		const float Ch = (1.f - Sm(0.065f - Aa, 0.065f + Aa, Abs(Cu - (0.72f - Dy * 1.15f)))) * (1.f - Sm(0.36f - Aa, 0.40f + Aa, Dy));
		return FColor(255, 255, 255, U8(Max(Ch * 0.95f, (1.f - Sm(0.032f - Aa, 0.032f + Aa, Dy)) * Sm(0.12f, 0.18f, Cu) * (1.f - Sm(0.44f, 0.50f, Cu)) * 0.55f)));
	});
}

UTexture2D* FMobaArenaArt::CreateHeroPortraitTexture(int32 Size)
{
	const int32 S = FMath::Max(Size, 32);
	const float Aa = 2.4f / S;
	return BuildTex(S, true, TA_Clamp, [Aa](float, float, float Nx, float Ny)
	{
		const V2 P(Nx, Ny);
		const float Ax = Abs(Nx), Bg = Sat(1.f - Dist(P, { 0, -0.05f }) * 0.78f);
		C4 Col(Lerp(0.03f, 0.08f, Bg), Lerp(0.06f, 0.19f, Bg), Lerp(0.14f, 0.36f, Bg), 1.f);
		Glow(Col, { 0.14f, 0.72f, 0.96f, 1 }, PowS(1.f - Dist(P, { 0, -0.10f }) / 0.85f, 2.2f) * 0.38f);
		const float ShW = 0.42f + Sat((Ny - 0.24f) / 0.76f) * 0.48f, ShM = Sm(0.20f - Aa, 0.28f + Aa, Ny) * (1.f - Sm(ShW - Aa, ShW + Aa, Ax));
		if (ShM > 0.f) { const float F = 0.82f + 0.18f * Cos(Ax * 10.f); Over(Col, { 0.10f * F, 0.24f * F, 0.52f * F, ShM }); }
		const float HdW = 0.04f + PowS((Ny + 0.78f) / 1.15f, 0.65f) * 0.50f - Max(0.f, Ny - 0.12f) * 0.25f;
		const float HdM = Sm(-0.78f - Aa, -0.74f + Aa, Ny) * (1.f - Sm(0.36f - Aa, 0.42f + Aa, Ny)) * (1.f - Sm(HdW - Aa, HdW + Aa, Ax));
		if (HdM > 0.f) { const float Rl = Sm(HdW - 0.10f, HdW, Ax); Over(Col, { Lerp(0.11f, 0.22f, Rl), Lerp(0.27f, 0.56f, Rl), Lerp(0.58f, 0.88f, Rl), HdM }); }
		const float Trim = (1.f - Sm(0.025f, 0.050f, Abs(Ny - (0.34f + (0.28f - Ax) * 0.75f)))) * (1.f - Sm(0.34f, 0.40f, Ax)) * Sm(0.24f, 0.30f, Ny);
		Over(Col, { 0.95f, 0.76f, 0.34f, Trim * 0.95f });
		Over(Col, { 0.02f, 0.03f, 0.07f, (1.f - Sm(0.90f - Aa, 1.f + Aa, V2(Nx / 0.28f, (Ny + 0.04f) / 0.35f).Size())) * 0.96f });
		const float EL = V2((Nx + 0.12f) / 0.075f, (Ny + 0.05f) / 0.038f).Size(), ER = V2((Nx - 0.12f) / 0.075f, (Ny + 0.05f) / 0.038f).Size();
		Glow(Col, { 0.18f, 0.88f, 1, 1 }, Max(PowS(1.f - EL * 0.35f, 2.5f), PowS(1.f - ER * 0.35f, 2.5f)) * 0.65f);
		Over(Col, { 0.88f, 0.99f, 1, Max(1.f - Sm(0.55f, 1.05f, EL), 1.f - Sm(0.55f, 1.05f, ER)) });
		ApplyIconFrame(P, Aa, Col, { 0.82f, 0.66f, 0.32f, 1 });
		return ToBgra(Col);
	});
}

UTexture2D* FMobaArenaArt::CreateAbilityIconTexture(int32 SlotIndex, int32 Size)
{
	const int32 S = FMath::Max(Size, 32);
	const float Aa = 2.6f / S;
	return BuildTex(S, true, TA_Clamp, [SlotIndex, Aa](float, float, float Nx, float Ny)
	{
		const V2 P(Nx, Ny);
		const float R = P.Size();
		C4 Col(0.03f, 0.08f, 0.18f, 1), Rim(0.32f, 0.78f, 0.96f, 1);
		if (SlotIndex == 0) // Q: Arcane Bolt
		{
			const float Sp = Min(DistSeg(P, { -0.62f, 0.62f }, { 0.56f, -0.56f }), Min(DistSeg(P, { 0.56f, -0.56f }, { 0.18f, -0.46f }), DistSeg(P, { 0.56f, -0.56f }, { 0.46f, -0.18f })));
			Glow(Col, { 0.12f, 0.76f, 1, 1 }, PowS(1.f - Sp / 0.42f, 2.2f) * 0.95f);
			Glow(Col, { 0.55f, 0.95f, 1, 1 }, PowS(1.f - Dist(P, { 0.56f, -0.56f }) / 0.48f, 2.4f) * 0.85f);
			Over(Col, { 0.92f, 0.99f, 1, 1.f - Sm(0.055f - Aa, 0.085f + Aa, Sp) });
			for (const V2& Pt : { V2(-0.32f, 0.08f), V2(-0.08f, 0.36f), V2(-0.50f, 0.32f) }) Glow(Col, { 0.45f, 0.95f, 1, 1 }, PowS(1.f - Dist(P, Pt) / 0.14f, 2.5f));
		}
		else if (SlotIndex == 1) // W: Shockwave
		{
			Col = { 0.06f, 0.07f, 0.18f, 1 }; Rim = { 0.92f, 0.74f, 0.34f, 1 };
			Glow(Col, { 0.98f, 0.74f, 0.24f, 1 }, PowS(Abs(Cos(Atan2(Ny, Nx) * 4.f)), 6.f) * Sat(1.f - R / 0.95f) * 0.75f + (1.f - Sm(0.045f, 0.11f, Abs(R - 0.56f))) * 0.85f);
			Glow(Col, { 0.28f, 0.90f, 1, 1 }, (1.f - Sm(0.035f, 0.09f, Abs(R - 0.28f))) * 0.85f);
			Glow(Col, { 1, 0.97f, 0.84f, 1 }, PowS(1.f - R / 0.24f, 2.f));
		}
		else if (SlotIndex == 2) // E: Phase Step
		{
			Col = { 0.07f, 0.04f, 0.18f, 1 }; Rim = { 0.68f, 0.42f, 0.98f, 1 };
			Glow(Col, { 0.55f, 0.28f, 0.98f, 1 }, (1.f - Sm(0.04f, 0.24f, Abs(Ny + 0.18f * Sin(Nx * 3.1f) - 0.05f))) * 0.65f);
			const float GA = V2((Nx + 0.34f) / 0.22f, (Ny - 0.04f) / 0.42f).Size(), GB = V2((Nx - 0.28f) / 0.24f, (Ny + 0.06f) / 0.46f).Size();
			Over(Col, { 0.62f, 0.38f, 0.98f, (1.f - Sm(0.65f, 1.05f, GA)) * 0.65f });
			Glow(Col, { 0.22f, 0.92f, 1, 1 }, PowS(1.f - GB * 0.68f, 2.f) * 0.95f);
			Over(Col, { 0.86f, 0.98f, 1, (1.f - Sm(0.55f, 0.95f, GB)) * 0.85f });
		}
		else // R: Astral Meteor
		{
			Col = { 0.16f, 0.04f, 0.05f, 1 }; Rim = { 1, 0.56f, 0.20f, 1 };
			const V2 Head(0.26f, 0.24f);
			const float Tail = DistSeg(P, { -0.68f, -0.66f }, Head), Core = Dist(P, Head);
			Glow(Col, { 1, 0.34f, 0.10f, 1 }, PowS(1.f - Tail / 0.46f, 1.9f) * 0.95f);
			Glow(Col, { 1, 0.64f, 0.18f, 1 }, (1.f - Sm(0.03f, 0.09f, Abs(V2((Nx - 0.22f) / 0.54f, (Ny - 0.38f) / 0.24f).Size() - 1.f))) * 0.80f);
			Glow(Col, { 1, 0.92f, 0.55f, 1 }, PowS(1.f - Core / 0.36f, 2.f) * 1.1f);
			Over(Col, { 1, 0.99f, 0.88f, 1.f - Sm(0.13f, 0.20f, Core) });
		}
		ApplyIconFrame(P, Aa, Col, Rim);
		return ToBgra(Col);
	});
}

UTexture2D* FMobaArenaArt::CreateRelicIconTexture(int32 ItemSlot, int32 Size)
{
	const int32 S = FMath::Max(Size, 32);
	const float Aa = 2.6f / S;
	return BuildTex(S, true, TA_Clamp, [ItemSlot, Aa](float, float, float Nx, float Ny)
	{
		const V2 P(Nx, Ny);
		C4 Col(0.05f, 0.08f, 0.13f, 1), Rim(0.76f, 0.64f, 0.38f, 1);
		if (ItemSlot == 0) // Windstrider Boots
		{
			Col = { 0.04f, 0.10f, 0.13f, 1 };
			const float Shaft = (1.f - Sm(0.22f, 0.26f, Abs(Nx + 0.14f))) * Sm(-0.46f, -0.40f, Ny) * (1.f - Sm(0.46f, 0.52f, Ny));
			const float Foot = Sm(-0.36f, -0.30f, Nx) * (1.f - Sm(0.48f, 0.54f, Nx)) * Sm(0.18f, 0.24f, Ny) * (1.f - Sm(0.50f, 0.56f, Ny));
			Over(Col, { 0.76f, 0.58f, 0.26f, Max(Shaft, Foot) });
			Glow(Col, { 0.24f, 0.92f, 0.88f, 1 }, PowS(1.f - Min(DistSeg(P, { 0.04f, -0.10f }, { 0.62f, -0.46f }), DistSeg(P, { 0.06f, 0.06f }, { 0.58f, -0.18f })) / 0.20f, 2.f) * 0.95f);
		}
		else if (ItemSlot == 1) // Runic Tome
		{
			Col = { 0.05f, 0.06f, 0.16f, 1 };
			const V2 R(Nx * 0.94f - Ny * 0.34f, Nx * 0.34f + Ny * 0.94f);
			const float Book = (1.f - Sm(0.42f, 0.46f, Abs(R.X))) * (1.f - Sm(0.54f, 0.58f, Abs(R.Y)));
			Over(Col, { 0.32f, 0.16f, 0.14f, Book });
			Over(Col, { 0.88f, 0.70f, 0.28f, (1.f - Sm(0.08f, 0.12f, Abs(R.X + 0.34f))) * Book * 0.95f });
			Glow(Col, { 0.22f, 0.90f, 1, 1 }, (1.f - Sm(0.02f, 0.12f, Abs(R.Size() - 0.18f))) * Book);
			Glow(Col, { 0.40f, 0.95f, 1, 1 }, PowS(1.f - R.Size() / 0.28f, 2.2f) * 0.65f);
		}
		else if (ItemSlot == 2) // Vitality Ruby
		{
			Col = { 0.14f, 0.03f, 0.05f, 1 }; Rim = { 0.95f, 0.32f, 0.30f, 1 };
			const float Oct = Max(Max(Abs(Nx), Abs(Ny)), (Abs(Nx) + Abs(Ny)) * 0.74f), Gem = 1.f - Sm(0.50f - Aa, 0.54f + Aa, Oct), F = Sat(0.58f - Nx * 0.45f - Ny * 0.45f);
			Glow(Col, { 1, 0.22f, 0.24f, 1 }, PowS(1.f - Oct / 0.85f, 2.4f) * 0.55f);
			Over(Col, { 0.55f + 0.45f * F, 0.06f + 0.26f * F, 0.10f + 0.22f * F, Gem });
			Over(Col, { 1, 0.86f, 0.84f, (1.f - Sm(0.10f, 0.22f, Dist(P, { -0.18f, -0.20f }))) * Gem * 0.85f });
		}
		else // Mana Sapphire
		{
			Col = { 0.03f, 0.07f, 0.16f, 1 }; Rim = { 0.28f, 0.82f, 1, 1 };
			const float W = Lerp(0.10f, 0.52f, Sat((Ny + 0.62f) / 0.96f)), Gem = 1.f - Sm(0.92f - Aa, 1.f + Aa, V2(Nx / Max(W, 0.08f), (Ny - 0.04f) / 0.60f).Size()), F = Sat(0.55f - Nx * 0.50f - Ny * 0.35f);
			Glow(Col, { 0.16f, 0.78f, 1, 1 }, PowS(1.f - P.Size() / 0.85f, 2.2f) * 0.55f);
			Over(Col, { 0.06f + 0.32f * F, 0.36f + 0.52f * F, 0.72f + 0.28f * F, Gem });
			Over(Col, { 0.88f, 0.99f, 1, (1.f - Sm(0.08f, 0.18f, Dist(P, { -0.12f, -0.06f }))) * Gem * 0.90f });
		}
		ApplyIconFrame(P, Aa, Col, Rim);
		return ToBgra(Col);
	});
}

UTexture2D* FMobaArenaArt::CreateCrystalBadgeTexture(bool bAzureTeam, int32 Size)
{
	const int32 S = FMath::Max(Size, 32);
	const float Aa = 2.6f / S;
	const C4 Dark = bAzureTeam ? C4(0.06f, 0.32f, 0.68f, 1) : C4(0.68f, 0.12f, 0.08f, 1);
	const C4 Mid = bAzureTeam ? C4(0.18f, 0.78f, 0.98f, 1) : C4(0.98f, 0.36f, 0.14f, 1);
	const C4 Hi = bAzureTeam ? C4(0.76f, 0.98f, 1, 1) : C4(1, 0.84f, 0.48f, 1);
	return BuildTex(S, true, TA_Clamp, [=](float, float, float Nx, float Ny)
	{
		const float Main = 1.f - Sm(0.84f - Aa, 0.88f + Aa, Max(Abs(Nx) * 2.05f, Abs(Nx) * 1.15f + Abs(Ny) * 0.92f));
		const float Shards = Max(1.f - Sm(0.82f - Aa, 0.90f + Aa, Abs(Nx + 0.62f) * 3.8f + Abs(Ny + 0.12f) * 2.2f), 1.f - Sm(0.82f - Aa, 0.90f + Aa, Abs(Nx - 0.62f) * 3.8f + Abs(Ny - 0.08f) * 2.2f));
		C4 Col(Mid.R, Mid.G, Mid.B, PowS(1.f - Sqrt(Nx * Nx + Ny * Ny) / 0.96f, 2.5f) * 0.35f);
		if (Main > 0.f)
		{
			C4 F = FMath::Lerp(Dark, Mid, Sm(-0.04f, 0.04f, -Nx));
			F = FMath::Lerp(F, Hi, Sat((1.f - Sm(0.02f, 0.11f, Abs(Nx))) * (1.f - Abs(Ny) * 0.65f) * 0.85f + (Ny < -0.25f ? 0.30f : 0.f)));
			F.A = Main; Over(Col, F);
		}
		if (Shards > 0.f) Over(Col, { Hi.R, Hi.G, Hi.B, Shards * 0.92f });
		return ToBgra(Col);
	});
}
