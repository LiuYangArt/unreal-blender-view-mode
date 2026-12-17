#include "BlenderViewportOverlay.h"

#include "Fonts/FontMeasure.h"
#include "Framework/Application/SlateApplication.h"
#include "Rendering/DrawElements.h"
#include "Styling/AppStyle.h"
#include "Styling/CoreStyle.h"

void SBlenderViewportOverlay::Construct(const FArguments& InArgs)
{
	SetVisibility(EVisibility::HitTestInvisible);
}

void SBlenderViewportOverlay::UpdateState(const FBlenderOverlayState& InState)
{
	State = InState;
}

int32 SBlenderViewportOverlay::OnPaint(
	const FPaintArgs& Args,
	const FGeometry& AllottedGeometry,
	const FSlateRect& MyCullingRect,
	FSlateWindowElementList& OutDrawElements,
	int32 LayerId,
	const FWidgetStyle& InWidgetStyle,
	bool bParentEnabled) const
{
	if (!State.bVisible)
	{
		return LayerId;
	}

	const FVector2D ViewSize = AllottedGeometry.GetLocalSize();

	// 1. Projected 3D axis guide lines
	for (const FBlenderOverlayLine& Line : State.GuideLines)
	{
		TArray<FVector2D> Points;
		Points.Add(Line.Start);
		Points.Add(Line.End);

		FSlateDrawElement::MakeLines(
			OutDrawElements,
			LayerId,
			AllottedGeometry.ToPaintGeometry(),
			Points,
			ESlateDrawEffect::None,
			Line.Color,
			true,
			Line.Thickness);
	}

	// 2. Pivot-to-cursor / Base-to-target tether line
	if (State.bHasTether)
	{
		TArray<FVector2D> TetherPoints;
		TetherPoints.Add(State.PivotLocalPos);
		TetherPoints.Add(State.CursorLocalPos);

		FSlateDrawElement::MakeLines(
			OutDrawElements,
			LayerId,
			AllottedGeometry.ToPaintGeometry(),
			TetherPoints,
			ESlateDrawEffect::None,
			FLinearColor(1.0f, 1.0f, 1.0f, 0.55f),
			true,
			1.25f);
	}

	// 2b. Snap base / pivot / target reticle markers
	const FSlateFontInfo TagFont = FCoreStyle::GetDefaultFontStyle("Bold", 8);
	TSharedRef<FSlateFontMeasure> FontMeasure = FSlateApplication::Get().GetRenderer()->GetFontMeasureService();

	for (const FBlenderOverlayMarker& Marker : State.Markers)
	{
		const FVector2D C = Marker.LocalPos;
		const float R = Marker.Radius;
		TArray<FVector2D> Loop;
		if (Marker.Shape == EBlenderMarkerShape::Diamond)
		{
			Loop.Add(C + FVector2D(0.0f, -R));
			Loop.Add(C + FVector2D(R, 0.0f));
			Loop.Add(C + FVector2D(0.0f, R));
			Loop.Add(C + FVector2D(-R, 0.0f));
			Loop.Add(C + FVector2D(0.0f, -R));
		}
		else if (Marker.Shape == EBlenderMarkerShape::Triangle)
		{
			Loop.Add(C + FVector2D(0.0f, -R * 1.15f));
			Loop.Add(C + FVector2D(R * 1.05f, R * 0.85f));
			Loop.Add(C + FVector2D(-R * 1.05f, R * 0.85f));
			Loop.Add(C + FVector2D(0.0f, -R * 1.15f));
		}
		else
		{
			Loop.Add(C + FVector2D(-R, -R));
			Loop.Add(C + FVector2D(R, -R));
			Loop.Add(C + FVector2D(R, R));
			Loop.Add(C + FVector2D(-R, R));
			Loop.Add(C + FVector2D(-R, -R));
		}

		// Dark outer halo for contrast on bright meshes
		FSlateDrawElement::MakeLines(
			OutDrawElements,
			LayerId + 1,
			AllottedGeometry.ToPaintGeometry(),
			Loop,
			ESlateDrawEffect::None,
			FLinearColor(0.0f, 0.0f, 0.0f, 0.75f),
			true,
			3.5f);

		FSlateDrawElement::MakeLines(
			OutDrawElements,
			LayerId + 2,
			AllottedGeometry.ToPaintGeometry(),
			Loop,
			ESlateDrawEffect::None,
			Marker.Color,
			true,
			2.0f);

		// Center crosshair dot
		TArray<FVector2D> CrossH = { C + FVector2D(-3.0f, 0.0f), C + FVector2D(3.0f, 0.0f) };
		TArray<FVector2D> CrossV = { C + FVector2D(0.0f, -3.0f), C + FVector2D(0.0f, 3.0f) };
		FSlateDrawElement::MakeLines(OutDrawElements, LayerId + 2, AllottedGeometry.ToPaintGeometry(), CrossH, ESlateDrawEffect::None, Marker.Color, true, 1.5f);
		FSlateDrawElement::MakeLines(OutDrawElements, LayerId + 2, AllottedGeometry.ToPaintGeometry(), CrossV, ESlateDrawEffect::None, Marker.Color, true, 1.5f);

		if (!Marker.Tag.IsEmpty())
		{
			const FVector2D TagSize = FontMeasure->Measure(Marker.Tag, TagFont);
			const FVector2D TagPos = C + FVector2D(R + 5.0f, -TagSize.Y * 0.5f);
			FSlateDrawElement::MakeBox(
				OutDrawElements,
				LayerId + 2,
				AllottedGeometry.ToPaintGeometry(TagSize + FVector2D(8.0f, 4.0f), FSlateLayoutTransform(TagPos - FVector2D(4.0f, 2.0f))),
				FAppStyle::GetBrush(TEXT("WhiteBrush")),
				ESlateDrawEffect::None,
				FLinearColor(0.04f, 0.04f, 0.06f, 0.80f));
			FSlateDrawElement::MakeText(
				OutDrawElements,
				LayerId + 3,
				AllottedGeometry.ToPaintGeometry(TagSize, FSlateLayoutTransform(TagPos)),
				Marker.Tag,
				TagFont,
				ESlateDrawEffect::None,
				Marker.Color);
		}
	}

	// 3. Top-center translucent HUD pill
	const FSlateFontInfo HeaderFont = FCoreStyle::GetDefaultFontStyle("Bold", 11);
	const FSlateFontInfo SubFont = FCoreStyle::GetDefaultFontStyle("Regular", 9);

	const FVector2D HeaderSize = FontMeasure->Measure(State.HeaderText, HeaderFont);
	const FVector2D SubSize = State.SubText.IsEmpty()
		? FVector2D::ZeroVector
		: FontMeasure->Measure(State.SubText, SubFont);

	const float PadX = 14.0f;
	const float PadY = 7.0f;
	const float LineGap = State.SubText.IsEmpty() ? 0.0f : 3.0f;
	const float BoxWidth = FMath::Max(HeaderSize.X, SubSize.X) + PadX * 2.0f + 4.0f;
	const float BoxHeight = HeaderSize.Y + SubSize.Y + LineGap + PadY * 2.0f;

	const FVector2D BoxPos(FMath::Max(12.0f, (ViewSize.X - BoxWidth) * 0.5f), 44.0f);
	const FVector2D BoxSize(BoxWidth, BoxHeight);

	const FSlateBrush* WhiteBrush = FAppStyle::GetBrush(TEXT("WhiteBrush"));

	// Background box
	FSlateDrawElement::MakeBox(
		OutDrawElements,
		LayerId + 1,
		AllottedGeometry.ToPaintGeometry(BoxSize, FSlateLayoutTransform(BoxPos)),
		WhiteBrush,
		ESlateDrawEffect::None,
		FLinearColor(0.05f, 0.05f, 0.07f, 0.84f));

	// Left accent bar
	FSlateDrawElement::MakeBox(
		OutDrawElements,
		LayerId + 2,
		AllottedGeometry.ToPaintGeometry(FVector2D(4.0f, BoxHeight), FSlateLayoutTransform(BoxPos)),
		WhiteBrush,
		ESlateDrawEffect::None,
		State.AccentColor);

	// Header text
	FSlateDrawElement::MakeText(
		OutDrawElements,
		LayerId + 3,
		AllottedGeometry.ToPaintGeometry(HeaderSize, FSlateLayoutTransform(BoxPos + FVector2D(PadX + 4.0f, PadY))),
		State.HeaderText,
		HeaderFont,
		ESlateDrawEffect::None,
		FLinearColor(0.96f, 0.96f, 0.98f, 1.0f));

	// Subtext hint
	if (!State.SubText.IsEmpty())
	{
		FSlateDrawElement::MakeText(
			OutDrawElements,
			LayerId + 3,
			AllottedGeometry.ToPaintGeometry(
				SubSize,
				FSlateLayoutTransform(BoxPos + FVector2D(PadX + 4.0f, PadY + HeaderSize.Y + LineGap))),
			State.SubText,
			SubFont,
			ESlateDrawEffect::None,
			FLinearColor(0.70f, 0.72f, 0.76f, 1.0f));
	}

	return LayerId + 4;
}
