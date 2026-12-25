install(PROGRAMS search.py DESTINATION bin RENAME pt-search)
install(FILES plasma-runner-ptsearch.desktop DESTINATION share/krunner/dbusplugins)
install(CODE [[
    set(service_dir "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/share/dbus-1/services")
    file(MAKE_DIRECTORY "${service_dir}")
    file(WRITE "${service_dir}/org.kde.runners.ptsearch.service"
        "[D-BUS Service]\nName=org.kde.runners.ptsearch\nExec=\"${CMAKE_INSTALL_PREFIX}/bin/pt-search\" --runner\n")
]])
