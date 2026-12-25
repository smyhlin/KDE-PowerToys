find_package(KF6DBusAddons REQUIRED)
add_executable(pt-paste main.cpp)
target_link_libraries(pt-paste PRIVATE Qt6::Widgets KF6::DBusAddons)
install(TARGETS pt-paste DESTINATION bin)
