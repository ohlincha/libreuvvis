# Installation and packages: Linux .deb (CPack), macOS app bundle, Windows folder (+ Inno Setup in CI).
include(GNUInstallDirs)

if(LIBREUVVIS_GUI)
  set_target_properties(libreuvvis-gui PROPERTIES
    MACOSX_BUNDLE_GUI_IDENTIFIER io.github.ohlincha.libreuvvis
    MACOSX_BUNDLE_BUNDLE_NAME LibreUVVis
    MACOSX_BUNDLE_SHORT_VERSION_STRING ${PROJECT_VERSION}
    MACOSX_BUNDLE_BUNDLE_VERSION ${PROJECT_VERSION}
    MACOSX_BUNDLE_ICON_FILE LibreUVVis.icns)
  if(APPLE)
    configure_file(resources/icon.icns ${CMAKE_CURRENT_BINARY_DIR}/LibreUVVis.icns COPYONLY)
    target_sources(libreuvvis-gui PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/LibreUVVis.icns)
    set_source_files_properties(${CMAKE_CURRENT_BINARY_DIR}/LibreUVVis.icns PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
  elseif(WIN32)
    set(ICON_FILE ${CMAKE_CURRENT_SOURCE_DIR}/resources/icon.ico)
    configure_file(packaging/windows/libreuvvis.rc ${CMAKE_CURRENT_BINARY_DIR}/libreuvvis.rc @ONLY)
    target_sources(libreuvvis-gui PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/libreuvvis.rc)
  endif()
endif()

if(WIN32)
  install(TARGETS libreuvvis-cli RUNTIME DESTINATION .)
  if(LIBREUVVIS_GUI)
    install(TARGETS libreuvvis-gui RUNTIME DESTINATION .)
  endif()
  install(FILES LICENSE DESTINATION . RENAME LICENSE.txt)
  install(FILES AGENTS.md README.md DESTINATION .)
  set(CMAKE_INSTALL_SYSTEM_RUNTIME_DESTINATION .)
  set(CMAKE_INSTALL_UCRT_LIBRARIES OFF)
  include(InstallRequiredSystemLibraries)
elseif(APPLE)
  if(LIBREUVVIS_GUI)
    install(TARGETS libreuvvis-gui BUNDLE DESTINATION .)
    install(TARGETS libreuvvis-cli RUNTIME DESTINATION LibreUVVis.app/Contents/MacOS)
  else()
    install(TARGETS libreuvvis-cli RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
  endif()
else()
  install(TARGETS libreuvvis-cli RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
  if(LIBREUVVIS_GUI)
    install(TARGETS libreuvvis-gui RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
    install(FILES packaging/linux/io.github.ohlincha.libreuvvis.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
    install(FILES resources/icon.png DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/256x256/apps
            RENAME io.github.ohlincha.libreuvvis.png)
    install(FILES resources/icon.svg DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps
            RENAME io.github.ohlincha.libreuvvis.svg)
  endif()
  # Serial-port access for the logged-in user (uaccess), so the program works straight after installing
  install(FILES packaging/linux/70-libreuvvis.rules DESTINATION lib/udev/rules.d)

  install(FILES LICENSE DESTINATION ${CMAKE_INSTALL_DATADIR}/doc/libreuvvis RENAME copyright)
  install(FILES AGENTS.md README.md DESTINATION ${CMAKE_INSTALL_DATADIR}/doc/libreuvvis)

  set(CPACK_GENERATOR DEB)
  set(CPACK_PACKAGE_NAME libreuvvis)
  set(CPACK_PACKAGE_VENDOR "LibreUVVis contributors")
  set(CPACK_PACKAGE_CONTACT "LibreUVVis contributors <https://github.com/ohlincha/libreuvvis/issues>")
  set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Open software for UV/Vis spectrophotometers (Lambda 750/900, UV-2101PC)")
  set(CPACK_PACKAGE_DESCRIPTION "Connects to a PerkinElmer Lambda 750/900 or a Shimadzu UV-2101PC over RS-232,\n"
      " scans, shows absorbance or %T and saves CSV and JCAMP-DX; reads UV-2101PC .SPC files. A JSON command\n"
      " line and a local socket let an AI agent drive and observe the same session.")
  string(REPLACE ";" "" CPACK_PACKAGE_DESCRIPTION "${CPACK_PACKAGE_DESCRIPTION}")
  set(CPACK_PACKAGE_HOMEPAGE_URL "https://github.com/ohlincha/libreuvvis")
  set(CPACK_PACKAGING_INSTALL_PREFIX /usr)
  set(CPACK_STRIP_FILES ON)
  set(CPACK_DEBIAN_FILE_NAME DEB-DEFAULT)
  set(CPACK_DEBIAN_PACKAGE_SECTION science)
  set(CPACK_DEBIAN_PACKAGE_MAINTAINER "${CPACK_PACKAGE_CONTACT}")
  set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
  set(CPACK_DEBIAN_PACKAGE_RECOMMENDS "qt6-wayland")
  set(CPACK_DEBIAN_PACKAGE_CONTROL_EXTRA "${CMAKE_CURRENT_SOURCE_DIR}/packaging/linux/postinst")
  include(CPack)
endif()
