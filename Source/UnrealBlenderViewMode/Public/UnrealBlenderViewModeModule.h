#pragma once

#include "CoreMinimal.h"
#include "Modules/ModuleInterface.h"

class FBlenderViewModeInputProcessor;
class FUICommandList;

class FUnrealBlenderViewModeModule : public IModuleInterface
{
public:
	virtual void StartupModule() override;
	virtual void ShutdownModule() override;

	static FUnrealBlenderViewModeModule& Get();
	static bool IsAvailable();

	bool IsBlenderModeEnabled() const;
	void SetBlenderModeEnabled(bool bEnable);
	void ToggleBlenderMode();

	bool IsHideGizmoEnabled() const;
	void SetHideGizmoEnabled(bool bHide);
	void ToggleHideGizmo();

private:
	void RegisterMenus();
	void ExtendViewportToolbar(FName MenuName);

	TSharedPtr<FBlenderViewModeInputProcessor> InputProcessor;
	bool bBlenderModeEnabled = false;
};
