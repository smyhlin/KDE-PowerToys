install(PROGRAMS books.py DESTINATION bin RENAME pt-books)
configure_file(pt-books.desktop.in pt-books.desktop @ONLY)
install(PROGRAMS "${CMAKE_CURRENT_BINARY_DIR}/pt-books.desktop" DESTINATION share/kio/servicemenus)
