find_package(Qt6 REQUIRED COMPONENTS Widgets DBus Sql)
find_package(KF6Archive REQUIRED)
add_executable(pt-search main.cpp)
set_target_properties(pt-search PROPERTIES AUTOMOC ON)
target_link_libraries(pt-search PRIVATE Qt6::Widgets Qt6::DBus Qt6::Sql KF6::Archive)
install(TARGETS pt-search DESTINATION bin)
install(FILES plasma-runner-ptsearch.desktop DESTINATION share/krunner/dbusplugins)
install(CODE [[
    set(service_dir "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/share/dbus-1/services")
    file(MAKE_DIRECTORY "${service_dir}")
    file(WRITE "${service_dir}/org.kde.runners.ptsearch.service"
        "[D-BUS Service]\nName=org.kde.runners.ptsearch\nExec=\"${CMAKE_INSTALL_PREFIX}/bin/pt-search\" --runner\n")
]])
