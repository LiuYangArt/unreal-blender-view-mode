#include "UnrealBlenderViewModeModule.h"

#include "BlenderViewModeInputProcessor.h"
#include "BlenderViewModeSettings.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "HAL/IConsoleManager.h"
#include "Styling/AppStyle.h"
#include "ToolMenus.h"
#include "ToolMenuSection.h"

#define LOCTEXT_NAMESPACE "FUnrealBlenderViewModeModule"

DEFINE_LOG_CATEGORY_STATIC(LogUnrealBlenderViewMode, Log, All);

static FAutoConsoleCommand GCmdBlenderViewModeSetEnabled(
	TEXT("BlenderViewMode.SetEnabled"),
	TEXT("Enable (1) or disable (0) Blender View Mode in the editor viewport."),
	FConsoleCommandWithArgsDelegate::CreateLambda([](const TArray<FString>& Args)
	{
		if (!FUnrealBlenderViewModeModule::IsAvailable())
		{
			return;
		}
		const bool bEnable = (Args.Num() == 0)
			|| (Args[0] != TEXT("0") && !Args[0].Equals(TEXT("false"), ESearchCase::IgnoreCase));
		FUnrealBlenderViewModeModule::Get().SetBlenderModeEnabled(bEnable);
	}));

void FUnrealBlenderViewModeModule::StartupModule()
{
	const UBlenderViewModeSettings* Settings = GetDefault<UBlenderViewModeSettings>();
	bBlenderModeEnabled = Settings ? Settings->bEnabledByDefault : false;

	if (FSlateApplication::IsInitialized())
	{
		InputProcessor = MakeShared<FBlenderViewModeInputProcessor>(*this);
		FSlateApplication::Get().RegisterInputPreProcessor(InputProcessor, 0);
	}

	UToolMenus::RegisterStartupCallback(
		FSimpleMulticastDelegate::FDelegate::CreateRaw(this, &FUnrealBlenderViewModeModule::RegisterMenus));

	UE_LOG(LogUnrealBlenderViewMode, Log, TEXT("UnrealBlenderViewMode initialized (DefaultEnabled=%s)."),
		bBlenderModeEnabled ? TEXT("true") : TEXT("false"));
}

void FUnrealBlenderViewModeModule::ShutdownModule()
{
	if (UToolMenus::IsToolMenuUIEnabled())
	{
		UToolMenus::UnRegisterStartupCallback(this);
		UToolMenus::UnregisterOwner(this);
	}

	if (InputProcessor.IsValid())
	{
		InputProcessor->CancelActiveOperations();
		if (FSlateApplication::IsInitialized())
		{
			FSlateApplication::Get().UnregisterInputPreProcessor(InputProcessor);
		}
		InputProcessor.Reset();
	}
}

FUnrealBlenderViewModeModule& FUnrealBlenderViewModeModule::Get()
{
	return FModuleManager::LoadModuleChecked<FUnrealBlenderViewModeModule>("UnrealBlenderViewMode");
}

bool FUnrealBlenderViewModeModule::IsAvailable()
{
	return FModuleManager::Get().IsModuleLoaded("UnrealBlenderViewMode");
}

bool FUnrealBlenderViewModeModule::IsBlenderModeEnabled() const
{
	return bBlenderModeEnabled;
}

void FUnrealBlenderViewModeModule::SetBlenderModeEnabled(bool bEnable)
{
	if (bBlenderModeEnabled == bEnable)
	{
		return;
	}

	bBlenderModeEnabled = bEnable;
	if (InputProcessor.IsValid())
	{
		if (!bBlenderModeEnabled)
		{
			InputProcessor->CancelActiveOperations();
		}
		InputProcessor->SyncGizmoVisibility();
	}

	UE_LOG(LogUnrealBlenderViewMode, Log, TEXT("Blender View Mode %s."),
		bBlenderModeEnabled ? TEXT("ENABLED") : TEXT("DISABLED"));
}

void FUnrealBlenderViewModeModule::ToggleBlenderMode()
{
	SetBlenderModeEnabled(!bBlenderModeEnabled);
}

bool FUnrealBlenderViewModeModule::IsHideGizmoEnabled() const
{
	const UBlenderViewModeSettings* Settings = GetDefault<UBlenderViewModeSettings>();
	return Settings ? Settings->bHideGizmoWhenEnabled : false;
}

void FUnrealBlenderViewModeModule::SetHideGizmoEnabled(bool bHide)
{
	if (UBlenderViewModeSettings* Settings = GetMutableDefault<UBlenderViewModeSettings>())
	{
		if (Settings->bHideGizmoWhenEnabled != bHide)
		{
			Settings->bHideGizmoWhenEnabled = bHide;
			Settings->SaveConfig();
		}
	}

	if (InputProcessor.IsValid())
	{
		InputProcessor->SyncGizmoVisibility();
	}
}

void FUnrealBlenderViewModeModule::ToggleHideGizmo()
{
	SetHideGizmoEnabled(!IsHideGizmoEnabled());
}

void FUnrealBlenderViewModeModule::RegisterMenus()
{
	FToolMenuOwnerScoped OwnerScoped(this);

	// UE 5.9 Level Viewport toolbar (covers both Level Editor & Animation Mode)
	ExtendViewportToolbar(TEXT("LevelEditor.ViewportToolbar"));

	// UE 5.9 Persona / Animation Editor viewport toolbar
	ExtendViewportToolbar(TEXT("AnimationEditor.ViewportToolbar"));
}

void FUnrealBlenderViewModeModule::ExtendViewportToolbar(FName MenuName)
{
	UToolMenu* ToolbarMenu = UToolMenus::Get()->ExtendMenu(MenuName);
	if (!ToolbarMenu)
	{
		return;
	}

	FToolMenuSection& Section = ToolbarMenu->FindOrAddSection(TEXT("Left"));

	FToolMenuEntry ToggleEntry = FToolMenuEntry::InitToolBarButton(
		TEXT("UnrealBlenderViewModeToggle"),
		FUIAction(
			FExecuteAction::CreateRaw(this, &FUnrealBlenderViewModeModule::ToggleBlenderMode),
			FCanExecuteAction(),
			FIsActionChecked::CreateRaw(this, &FUnrealBlenderViewModeModule::IsBlenderModeEnabled)),
		LOCTEXT("BlenderModeLabel", "Blender"),
		LOCTEXT("BlenderModeTooltip",
			"Toggle Blender View Mode (Default Shortcut: Alt+W in 3D viewport):\n"
			"• Orbit: Alt+LMB / MMB (Turntable + Auto Depth)\n"
			"• Pan: Alt+Shift+LMB / Shift+MMB\n"
			"• Zoom: Alt+Ctrl+LMB / Ctrl+MMB / Wheel\n"
			"• Modal Transform: G / R / S  +  X / V(Y) / Z Axis Lock  +  B Set Snap Base / Temp Pivot  +  Numeric Input\n"
			"• Snap: G obeys UE Position Grid (Hold Ctrl = Pivot Target Snap); R/S Hold Ctrl toggles UE Rotation/Scale Snap\n"
			"• Clear Transform: Alt+G / Alt+R / Alt+S\n"
			"(Configure all keys & sensitivity in Editor Preferences → Plugins → Blender View Mode)"),
		FSlateIcon(FAppStyle::GetAppStyleSetName(), TEXT("EditorViewport.TranslateMode")),
		EUserInterfaceActionType::ToggleButton);

	ToggleEntry.InsertPosition = FToolMenuInsert(NAME_None, EToolMenuInsertType::Last);
	Section.AddEntry(ToggleEntry);

	FToolMenuEntry HideGizmoEntry = FToolMenuEntry::InitToolBarButton(
		TEXT("UnrealBlenderViewModeHideGizmo"),
		FUIAction(
			FExecuteAction::CreateRaw(this, &FUnrealBlenderViewModeModule::ToggleHideGizmo),
			FCanExecuteAction(),
			FIsActionChecked::CreateRaw(this, &FUnrealBlenderViewModeModule::IsHideGizmoEnabled)),
		LOCTEXT("HideGizmoLabel", "Hide Gizmo"),
		LOCTEXT("HideGizmoTooltip",
			"Hide the UE transform gizmo while Blender View Mode is active.\n"
			"Keeps Control Rig shapes visible and selectable; automatically restores the gizmo when Blender Mode is turned off."),
		FSlateIcon(FAppStyle::GetAppStyleSetName(), TEXT("Icons.Hidden")),
		EUserInterfaceActionType::ToggleButton);

	HideGizmoEntry.InsertPosition = FToolMenuInsert(TEXT("UnrealBlenderViewModeToggle"), EToolMenuInsertType::After);
	Section.AddEntry(HideGizmoEntry);

	FToolMenuEntry SnapMenuEntry = FToolMenuEntry::InitComboButton(
		TEXT("UnrealBlenderViewModeSnapMenu"),
		FUIAction(),
		FOnGetContent::CreateLambda([]() -> TSharedRef<SWidget>
		{
			FMenuBuilder MenuBuilder(/*bInShouldCloseWindowAfterMenuSelection=*/false, nullptr);

			auto AddSnapToggle = [&MenuBuilder](const FText& Label, const FText& Tooltip, bool UBlenderViewModeSettings::* MemberPtr)
			{
				MenuBuilder.AddMenuEntry(
					Label,
					Tooltip,
					FSlateIcon(),
					FUIAction(
						FExecuteAction::CreateLambda([MemberPtr]()
						{
							if (UBlenderViewModeSettings* Settings = GetMutableDefault<UBlenderViewModeSettings>())
							{
								Settings->*MemberPtr = !(Settings->*MemberPtr);
								Settings->SaveConfig();
							}
						}),
						FCanExecuteAction(),
						FIsActionChecked::CreateLambda([MemberPtr]()
						{
							const UBlenderViewModeSettings* Settings = GetDefault<UBlenderViewModeSettings>();
							return Settings ? (Settings->*MemberPtr) : false;
						})),
					NAME_None,
					EUserInterfaceActionType::ToggleButton);
			};

			MenuBuilder.BeginSection(TEXT("SnapTargets"), LOCTEXT("SnapTargetsHeading", "Snap Targets (B Key)"));
			AddSnapToggle(
				LOCTEXT("SnapVertexLabel", "Vertex"),
				LOCTEXT("SnapVertexTip", "Snap to mesh vertices / corners (StaticMesh & posed SkeletalMesh)."),
				&UBlenderViewModeSettings::bSnapToVertex);
			AddSnapToggle(
				LOCTEXT("SnapEdgeLabel", "Edge"),
				LOCTEXT("SnapEdgeTip", "Snap along real mesh edges (skips internal coplanar quad diagonals)."),
				&UBlenderViewModeSettings::bSnapToEdge);
			AddSnapToggle(
				LOCTEXT("SnapEdgeCenterLabel", "Edge Center"),
				LOCTEXT("SnapEdgeCenterTip", "Snap to midpoints of mesh edges."),
				&UBlenderViewModeSettings::bSnapToEdgeCenter);
			AddSnapToggle(
				LOCTEXT("SnapFaceLabel", "Face"),
				LOCTEXT("SnapFaceTip", "Snap anywhere onto mesh surfaces."),
				&UBlenderViewModeSettings::bSnapToFace);
			AddSnapToggle(
				LOCTEXT("SnapControlRigLabel", "Control Rig Control"),
				LOCTEXT("SnapControlRigTip", "Snap to Control Rig control centers in Animation Mode."),
				&UBlenderViewModeSettings::bSnapToControlRig);
			MenuBuilder.EndSection();

			MenuBuilder.BeginSection(TEXT("SnapFilters"), LOCTEXT("SnapFiltersHeading", "Snap Mode & Filters"));
			AddSnapToggle(
				LOCTEXT("SnapBoundingBoxLabel", "Bounding Box Mode (OBB)"),
				LOCTEXT("SnapBoundingBoxTip", "Snap only to each object's oriented bounding box (rotates with object; uses per-instance/per-component OBB inside PackedLevelActors & ISMs) with live 3D wireframe preview."),
				&UBlenderViewModeSettings::bSnapToBoundingBox);
			AddSnapToggle(
				LOCTEXT("SnapIgnoreTranslucentDecalsLabel", "Ignore Translucent & Decals"),
				LOCTEXT("SnapIgnoreTranslucentDecalsTip", "Pass through and ignore Mesh Decals (Deferred Decal materials) and translucent/additive meshes when snapping. Selected meshes still snap to themselves during B-key base picking."),
				&UBlenderViewModeSettings::bIgnoreTranslucentAndDecalsWhenSnapping);
			MenuBuilder.EndSection();

			return MenuBuilder.MakeWidget();
		}),
		LOCTEXT("SnapMenuLabel", "Snap"),
		LOCTEXT("SnapMenuTooltip", "Choose which snap elements are active when using B (Set Snap Base / Temp Pivot) during G / R / S."),
		FSlateIcon(FAppStyle::GetAppStyleSetName(), TEXT("EditorViewport.LocationGridSnap")));

	SnapMenuEntry.InsertPosition = FToolMenuInsert(TEXT("UnrealBlenderViewModeHideGizmo"), EToolMenuInsertType::After);
	Section.AddEntry(SnapMenuEntry);
}

#undef LOCTEXT_NAMESPACE

IMPLEMENT_MODULE(FUnrealBlenderViewModeModule, UnrealBlenderViewMode)
