find_package(Qt6 REQUIRED COMPONENTS Widgets DBus Sql)
find_package(KF6Archive REQUIRED)
add_executable(pt-search main.cpp)
set_target_properties(pt-search PROPERTIES AUTOMOC ON)
target_link_libraries(pt-search PRIVATE Qt6::Widgets Qt6::DBus Qt6::Sql KF6::Archive)
install(TARGETS pt-search DESTINATION bin)
install(FILES plasma-runner-ptsearch.desktop DESTINATION share/krunner/dbusplugins)
# D-Bus does not expand systemd's %h. The bundle installer writes this file
# once it knows the recipient's absolute prefix.
if(NOT POWERTOYS_PREBUILT)
    install(CODE [[
        set(service "${CMAKE_INSTALL_PREFIX}/share/dbus-1/services/org.kde.runners.ptsearch.service")
        string(REPLACE "\\" "\\\\" runner "${CMAKE_INSTALL_PREFIX}/bin/pt-search")
        string(REPLACE "\"" "\\\"" runner "${runner}")
        file(WRITE "$ENV{DESTDIR}${service}"
            "[D-BUS Service]\nName=org.kde.runners.ptsearch\nExec=\"${runner}\" --runner\n")
        list(APPEND CMAKE_INSTALL_MANIFEST_FILES "${service}")
    ]])
endif()
