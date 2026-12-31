#pragma once

#include "Core/Delegates/Delegate.h"
#include "Core/LuminaMacros.h"
#include "Events/EventProcessor.h"
#include "Memory/SmartPtr.h"

namespace Lumina
{
	struct FKeyInput;
	struct FTextEditInput;
	struct FTouchInput;
	struct FWindowSpecs;
	struct FMouseButtonInput;
	struct FMouseMoveInput;
	struct FMouseScrollInput;
	class  FWindow;
	class  FInputViewport;

	class RUNTIME_API FApplication
	{
	public:

		FApplication();
		~FApplication();
		LE_NO_COPYMOVE(FApplication);
		
		// Opens the main window, starts the engine and runs its frames until one asks to exit. Returns the process exit code.
		int32 Run();

		void WindowResized(FWindow* Window, const FUIntVector2& Extent);

		// The first code other than zero is what the process ends with.
		static void RequestExit(int32 ExitCode = 0);

		// A packager starting the finished game once, hidden, to see that it opens its startup map.
		static bool IsPackageCheck();

		// Aborts a pending exit, including one triggered by the window X button.
		static void CancelExit();

		FEventProcessor& GetEventProcessor()	{ return EventProcessor; }

		// The main window starts hidden and appears with a finished frame in it, which is when this fires.
		TMulticastDelegate<void> OnMainWindowShown;

		// Null in editor builds; per-tool viewports own input there.
		FInputViewport* GetPrimaryViewport()	{ return PrimaryViewport.get(); }

	private:

		void CreateApplicationWindow();

		//~ Window input reaches the event processor through these rather than the window reaching for GApp.

		void ForwardKey(FWindow* Window, const FKeyInput& Input);
		void ForwardChar(FWindow* Window, uint32 Codepoint);
		void ForwardTextEdit(FWindow* Window, const FTextEditInput& Input);
		void ForwardTouch(FWindow* Window, const FTouchInput& Input);
		void ForwardMouseButton(FWindow* Window, const FMouseButtonInput& Input);
		void ForwardMouseMove(FWindow* Window, const FMouseMoveInput& Input);
		void ForwardScroll(FWindow* Window, const FMouseScrollInput& Input);
		void ForwardFileDrop(FWindow* Window, const TVector<FFixedString>& Paths, float MouseX, float MouseY);
		void ForwardClose(FWindow* Window);

		bool ShouldExit() const;

	protected:

		FEventProcessor				EventProcessor;
		FWindow*					MainWindow = nullptr;
		TUniquePtr<FInputViewport>	PrimaryViewport;

		bool bExitRequested			= false;
		int32 RequestedExitCode		= 0;
	};
	
	namespace Global
	{
		RUNTIME_API extern FApplication* GApp;
	}
}
