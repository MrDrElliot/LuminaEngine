using System;
using LuminaSharp;
using Lumina;

namespace Lumina.Examples;

// The data and commands of UI/Examples/Menu.rml. Put it on an entity beside a UI Page component that is Interactive.
[Reflect(UIDocument = "/Engine/Resources/Content/UI/Examples/Menu.rml", DataModel = "menu")]
public partial struct MenuExample : IComponent<MenuExample>
{
    [Property(Hidden, Bind, NoSerialize)] public string Tagline = "Press Continue, or wander the settings.";
    [Property(Hidden, Bind, NoSerialize)] public string Profile = "commander.lumina";
    [Property(Hidden, Bind, NoSerialize)] public bool Online = true;

    // Read by the modal's data-if, which drops the overlay out of the tree entirely when false.
    [Property(Hidden, Bind, NoSerialize)] public bool Confirming;

    [Property(Hidden, NoSerialize)] public bool Dark = true;
    [Property(Hidden, NoSerialize)] public int PlayCount;

    // A command only sees its own struct, so what reaches further is written down for the system below.
    [Property(Hidden, NoSerialize)] public bool WantsSettings;

    [Property(Bind)] public string ThemeLabel => Dark ? "Light theme" : "Dark theme";

    public MenuExample() { }

    [Function(Bind)]
    public void Play()
    {
        PlayCount++;
        Tagline = PlayCount >= 3 ? "Loading..." : $"Play pressed {PlayCount}x";
    }

    [Function(Bind)]
    public void ToggleTheme()
    {
        Dark = !Dark;
        Tagline = Dark ? "Dark theme" : "Light theme";
    }

    [Function(Bind)] public void OpenSettings() => WantsSettings = true;
    [Function(Bind)] public void Confirm() => Confirming = true;
    [Function(Bind)] public void Cancel() => Confirming = false;

    [Function(Bind)]
    public void Quit()
    {
        Confirming = false;
        Debug.Log("MenuExample: Quit confirmed.");
    }
}

// The settings dialog over the menu, composed inside Window.rml's chrome.
[Reflect(UIDocument = "/Engine/Resources/Content/UI/Examples/Composition/Settings.rml", DataModel = "settings")]
public partial struct SettingsExample : IComponent<SettingsExample>
{
    // Window.rml reads this through the composing document's model, so its chrome needs no data of its own.
    [Property(Hidden, Bind, NoSerialize)] public string Title = "Settings";

    [Property(Hidden, Bind, NoSerialize)] public int Volume = 70;

    // Each choice applies at once through its Change handler, which runs when the page writes the field, and Done is what keeps it.
    [Property(Hidden, Bind, NoSerialize, Change = nameof(ApplyFullscreen))] public bool Fullscreen;
    [Property(Hidden, Bind, NoSerialize, Change = nameof(ApplyVSync))] public bool VSync;
    [Property(Hidden, Bind, NoSerialize, Change = nameof(ApplyQuality))] public string Quality = "";

    [Property(Hidden, NoSerialize)] public bool Done;

    public SettingsExample() { }

    [Function(Bind)]
    public void RevertSettings()
    {
        GameUserSettings.RevertSettings();
        ReadSettings();
    }

    [Function(Bind)]
    public void CloseSettings()
    {
        GameUserSettings.SaveSettings();
        Done = true;
    }

    [Function(Bind)]
    public void ApplyPreset(string Preset)
    {
        Quality = Preset;
        ApplyQuality();
        Volume = Preset == "low" ? 30 : 90;
    }

    public void ReadSettings()
    {
        Fullscreen = GameUserSettings.GetWindowMode() != EWindowMode.Windowed;
        VSync = GameUserSettings.GetVSync();
        Quality = GameUserSettings.GetOverallQuality().ToString().ToLowerInvariant();
    }

    private void ApplyFullscreen()
    {
        GameUserSettings.SetWindowMode(Fullscreen ? EWindowMode.BorderlessFullscreen : EWindowMode.Windowed);
        GameUserSettings.ApplySettings();
    }

    private void ApplyVSync()
    {
        GameUserSettings.SetVSync(VSync);
        GameUserSettings.ApplySettings();
    }

    private void ApplyQuality()
    {
        if (Enum.TryParse(Quality, true, out EQualityLevel Level) && Level != EQualityLevel.Custom)
        {
            GameUserSettings.SetOverallQuality(Level);
            GameUserSettings.ApplySettings();
        }
    }
}

// A page is an entity, so opening a dialog spawns one and closing it destroys that.
[Reflect]
public sealed partial class MenuExampleSystem : CEntitySystem
{
    public TQuery<Write<MenuExample>> Menus = new();
    public TQuery<Read<SettingsExample>> Dialogs = new();

    public override void Configure() => RequireUpdate(EUpdateStage.PrePhysics);

    public override void OnUpdate(SSystemContext Context)
    {
        Menus.ForEach((FEntity Entity, Write<MenuExample> Menu) =>
        {
            if (!Menu.Value.WantsSettings)
            {
                return;
            }
            Menu.Value.WantsSettings = false;
            FEntity Dialog = Context.Create("Settings");
            Context.Emplace<SettingsExample>(Dialog).ReadSettings();
            Context.Emplace<SUIPageComponent>(Dialog).bInteractive = true;
        });
        Dialogs.ForEach((FEntity Entity, Read<SettingsExample> Dialog) =>
        {
            if (Dialog.Value.Done)
            {
                Context.Destroy(Entity);
            }
        });
    }
}
