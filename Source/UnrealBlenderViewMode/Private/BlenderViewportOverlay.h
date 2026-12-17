#pragma once

#include "CoreMinimal.h"
#include "Widgets/SLeafWidget.h"

struct FBlenderOverlayLine
{
	FVector2D Start = FVector2D::ZeroVector;
	FVector2D End = FVector2D::ZeroVector;
	FLinearColor Color = FLinearColor::White;
	float Thickness = 1.5f;
};

enum class EBlenderMarkerShape : uint8
{
	Square,
	Diamond,
	Triangle
};

struct FBlenderOverlayMarker
{
	FVector2D LocalPos = FVector2D::ZeroVector;
	FLinearColor Color = FLinearColor::White;
	float Radius = 7.0f;
	EBlenderMarkerShape Shape = EBlenderMarkerShape::Square;
	FString Tag;
};

struct FBlenderOverlayState
{
	bool bVisible = false;
	FString HeaderText;
	FString SubText;
	FLinearColor AccentColor = FLinearColor(0.95f, 0.55f, 0.15f, 1.0f);
	TArray<FBlenderOverlayLine> GuideLines;
	TArray<FBlenderOverlayMarker> Markers;
	bool bHasTether = false;
	FVector2D PivotLocalPos = FVector2D::ZeroVector;
	FVector2D CursorLocalPos = FVector2D::ZeroVector;
};

/**
 * Lightweight Slate overlay drawn on top of the active SEditorViewport during modal G/R/S transforms.
 * Renders 2D-projected infinite 3D axis guide lines, a pivot-to-cursor tether, and a compact HUD pill.
 */
class SBlenderViewportOverlay : public SLeafWidget
{
public:
	SLATE_BEGIN_ARGS(SBlenderViewportOverlay) {}
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);

	void UpdateState(const FBlenderOverlayState& InState);

	virtual int32 OnPaint(
		const FPaintArgs& Args,
		const FGeometry& AllottedGeometry,
		const FSlateRect& MyCullingRect,
		FSlateWindowElementList& OutDrawElements,
		int32 LayerId,
		const FWidgetStyle& InWidgetStyle,
		bool bParentEnabled) const override;

	virtual FVector2D ComputeDesiredSize(float LayoutScaleMultiplier) const override
	{
		return FVector2D::ZeroVector;
	}

private:
	FBlenderOverlayState State;
};
