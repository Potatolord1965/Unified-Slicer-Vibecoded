
list(APPEND SLIC3R_GUI_SOURCES
    GUI/DeviceHub/AnycubicProvider.hpp
    GUI/DeviceHub/AnycubicProvider.cpp
    GUI/DeviceHub/BambuLiveAccounts.hpp
    GUI/DeviceHub/BambuLiveAccounts.cpp
    GUI/DeviceHub/BuiltinCloudProviders.hpp
    GUI/DeviceHub/BuiltinCloudProviders.cpp
    GUI/DeviceHub/CloudAccounts.hpp
    GUI/DeviceHub/CloudAccounts.cpp
    GUI/DeviceHub/CloudPrinterProvider.hpp
    GUI/DeviceHub/CloudPrinterProvider.cpp
    GUI/DeviceHub/CloudPrinterProviderList.cpp
    GUI/DeviceHub/DeviceHubPanel.hpp
    GUI/DeviceHub/DeviceHubPanel.cpp
    GUI/DeviceHub/LocalPrintersProvider.hpp
    GUI/DeviceHub/LocalPrintersProvider.cpp
    GUI/DeviceHub/PrinterMarks.hpp
    GUI/DeviceHub/PrinterMarks.cpp
    GUI/DeviceHub/SdcpPrinterDialog.hpp
    GUI/DeviceHub/SdcpPrinterDialog.cpp
    GUI/DeviceHub/UltimakerProvider.hpp
    GUI/DeviceHub/UltimakerProvider.cpp
)
set(SLIC3R_GUI_SOURCES ${SLIC3R_GUI_SOURCES} PARENT_SCOPE)
