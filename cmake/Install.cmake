# Installation and packages: Linux .deb (CPack), macOS app bundle, Windows folder (+ Inno Setup in CI).
include(GNUInstallDirs)

if(LIBREECHEM_GUI)
  set_target_properties(dta-converter PROPERTIES
    MACOSX_BUNDLE_GUI_IDENTIFIER io.github.ohlincha.dtaconverter
    MACOSX_BUNDLE_BUNDLE_NAME "DTA Converter"
    MACOSX_BUNDLE_SHORT_VERSION_STRING ${PROJECT_VERSION}
    MACOSX_BUNDLE_BUNDLE_VERSION ${PROJECT_VERSION}
    MACOSX_BUNDLE_ICON_FILE DTAConverter.icns
    MACOSX_BUNDLE_INFO_PLIST ${CMAKE_CURRENT_SOURCE_DIR}/packaging/macos/Info.plist.in)
  if(APPLE)
    configure_file(resources/icon.icns ${CMAKE_CURRENT_BINARY_DIR}/DTAConverter.icns COPYONLY)
    target_sources(dta-converter PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/DTAConverter.icns)
    set_source_files_properties(${CMAKE_CURRENT_BINARY_DIR}/DTAConverter.icns PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
  elseif(WIN32)
    set(ICON_FILE ${CMAKE_CURRENT_SOURCE_DIR}/resources/icon.ico)
    configure_file(packaging/windows/dta-converter.rc ${CMAKE_CURRENT_BINARY_DIR}/dta-converter.rc @ONLY)
    target_sources(dta-converter PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/dta-converter.rc)
  endif()
endif()

if(WIN32)
  install(TARGETS dtaconvert RUNTIME DESTINATION .)
  if(LIBREECHEM_GUI)
    install(TARGETS dta-converter RUNTIME DESTINATION .)
  endif()
  install(FILES LICENSE DESTINATION . RENAME LICENSE.txt)
  set(CMAKE_INSTALL_SYSTEM_RUNTIME_DESTINATION .)
  set(CMAKE_INSTALL_UCRT_LIBRARIES OFF)
  include(InstallRequiredSystemLibraries)
elseif(APPLE)
  if(LIBREECHEM_GUI)
    install(TARGETS dta-converter BUNDLE DESTINATION .)
    install(TARGETS dtaconvert RUNTIME DESTINATION DTAConverter.app/Contents/MacOS)
  else()
    install(TARGETS dtaconvert RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
  endif()
else()
  install(TARGETS dtaconvert RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
  if(LIBREECHEM_GUI)
    install(TARGETS dta-converter RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
    install(FILES packaging/linux/io.github.ohlincha.dtaconverter.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
    install(FILES resources/icon.png DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/256x256/apps
            RENAME io.github.ohlincha.dtaconverter.png)
    install(FILES resources/icon.svg DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps
            RENAME io.github.ohlincha.dtaconverter.svg)
  endif()
  install(FILES LICENSE DESTINATION ${CMAKE_INSTALL_DATADIR}/doc/dta-converter RENAME copyright)

  set(CPACK_GENERATOR DEB)
  set(CPACK_PACKAGE_NAME dta-converter)
  set(CPACK_PACKAGE_VENDOR "LibreEchem contributors")
  set(CPACK_PACKAGE_CONTACT "LibreEchem contributors <https://github.com/ohlincha/libreechem/issues>")
  set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Gamry potentiostat data files (.DTA) to Excel and CSV")
  set(CPACK_PACKAGE_DESCRIPTION "Converts Gamry .DTA files (impedance, CV, chronoamperometry, ...) to Excel\n"
      " workbooks and CSV files: every setting in words, one sheet per data table, units in the column titles.")
  string(REPLACE ";" "" CPACK_PACKAGE_DESCRIPTION "${CPACK_PACKAGE_DESCRIPTION}")
  set(CPACK_PACKAGE_HOMEPAGE_URL "https://github.com/ohlincha/libreechem")
  set(CPACK_PACKAGING_INSTALL_PREFIX /usr)
  set(CPACK_STRIP_FILES ON)
  set(CPACK_DEBIAN_FILE_NAME DEB-DEFAULT)
  set(CPACK_DEBIAN_PACKAGE_SECTION science)
  set(CPACK_DEBIAN_PACKAGE_MAINTAINER "${CPACK_PACKAGE_CONTACT}")
  set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
  set(CPACK_DEBIAN_PACKAGE_RECOMMENDS "qt6-wayland")
  include(CPack)
endif()
