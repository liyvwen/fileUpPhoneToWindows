set(CMAKE_CXX_STANDARD 14)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTOUIC ON)

find_package(Qt5 5.15.2 REQUIRED COMPONENTS Widgets Network)

add_executable(LanFileTransfer
    main.cpp
    MainWindow.h
    MainWindow.cpp
    MainWindow.ui
    DeviceDiscovery.h
    DeviceDiscovery.cpp
    TransferServer.h
    TransferServer.cpp
    TransferClient.h
    TransferClient.cpp
)

target_link_libraries(LanFileTransfer PRIVATE
    Qt5::Widgets
    Qt5::Network
)
