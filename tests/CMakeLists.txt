find_package(Qt${QT_MAJOR_VERSION} REQUIRED COMPONENTS Test)

add_executable(dukto_network_tests
    tst_network.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../network/buddymessage.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../network/filedata.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../network/receiver.cpp
)

target_include_directories(dukto_network_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(dukto_network_tests PRIVATE
    Qt${QT_MAJOR_VERSION}::Core
    Qt${QT_MAJOR_VERSION}::Network
    Qt${QT_MAJOR_VERSION}::Test
)

add_test(NAME dukto_network_tests COMMAND dukto_network_tests)

add_executable(dukto_lanshare_tests
    tst_lanshare.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../network/filedata.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../network/lansharepacket.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../network/lanshareprotocol.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../network/lansharereceiver.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../network/lansharesender.cpp
)

target_include_directories(dukto_lanshare_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(dukto_lanshare_tests PRIVATE
    Qt${QT_MAJOR_VERSION}::Core
    Qt${QT_MAJOR_VERSION}::Network
    Qt${QT_MAJOR_VERSION}::Test
)

add_test(NAME dukto_lanshare_tests COMMAND dukto_lanshare_tests)
