#include "EditorPCH.h"
#include "WeatherFactories.h"

namespace Lumina
{
    TStrongObjectPtr<CObject> CWeatherPresetFactory::CreateNew(const FName& Name, CPackage* Package)
    {
        return NewObject<CWeatherPreset>(Package, Name);
    }

    TStrongObjectPtr<CObject> CRainWeatherLayerFactory::CreateNew(const FName& Name, CPackage* Package)
    {
        return NewObject<CRainWeatherLayer>(Package, Name);
    }

    TStrongObjectPtr<CObject> CSnowWeatherLayerFactory::CreateNew(const FName& Name, CPackage* Package)
    {
        return NewObject<CSnowWeatherLayer>(Package, Name);
    }

    TStrongObjectPtr<CObject> CCloudWeatherLayerFactory::CreateNew(const FName& Name, CPackage* Package)
    {
        return NewObject<CCloudWeatherLayer>(Package, Name);
    }

    TStrongObjectPtr<CObject> CEnvironmentWeatherLayerFactory::CreateNew(const FName& Name, CPackage* Package)
    {
        return NewObject<CEnvironmentWeatherLayer>(Package, Name);
    }

    TStrongObjectPtr<CObject> CWindWeatherLayerFactory::CreateNew(const FName& Name, CPackage* Package)
    {
        return NewObject<CWindWeatherLayer>(Package, Name);
    }
}
