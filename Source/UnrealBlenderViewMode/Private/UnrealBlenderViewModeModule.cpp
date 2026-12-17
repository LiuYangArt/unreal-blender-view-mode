#include "UnrealBlenderViewModeModule.h"

#include "BlenderViewModeInputProcessor.h"
#include "BlenderViewModeSettings.h"
#include "Framework/Application/SlateApplication.h"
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
			"Toggle Blender View Mode:\n"
			"• Orbit: Alt+LMB / MMB (Turntable + Auto Depth)\n"
			"• Pan: Alt+Shift+LMB / Shift+MMB\n"
			"• Zoom: Alt+Ctrl+LMB / Ctrl+MMB / Wheel\n"
			"• Modal Transform: G / R / S  +  X / V(Y) / Z Axis Lock  +  Numeric Input\n"
			"• Clear Transform: Alt+G / Alt+R / Alt+S\n"
			"(Configure keys & sensitivity in Editor Preferences → Plugins → Blender View Mode)"),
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
}

#undef LOCTEXT_NAMESPACE

IMPLEMENT_MODULE(FUnrealBlenderViewModeModule, UnrealBlenderViewMode)
