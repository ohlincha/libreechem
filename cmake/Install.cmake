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
  set_target_properties(libreechem PROPERTIES
    MACOSX_BUNDLE_GUI_IDENTIFIER io.github.ohlincha.libreechem
    MACOSX_BUNDLE_BUNDLE_NAME "LibreEchem"
    MACOSX_BUNDLE_SHORT_VERSION_STRING ${PROJECT_VERSION}
    MACOSX_BUNDLE_BUNDLE_VERSION ${PROJECT_VERSION}
    MACOSX_BUNDLE_ICON_FILE LibreEchem.icns
    MACOSX_BUNDLE_INFO_PLIST ${CMAKE_CURRENT_SOURCE_DIR}/packaging/macos/Info.plist.in)
  set_target_properties(librecycler PROPERTIES
    MACOSX_BUNDLE_GUI_IDENTIFIER io.github.ohlincha.librecycler
    MACOSX_BUNDLE_BUNDLE_NAME "LibreCycler"
    MACOSX_BUNDLE_SHORT_VERSION_STRING ${PROJECT_VERSION}
    MACOSX_BUNDLE_BUNDLE_VERSION ${PROJECT_VERSION}
    MACOSX_BUNDLE_ICON_FILE LibreCycler.icns
    MACOSX_BUNDLE_INFO_PLIST ${CMAKE_CURRENT_SOURCE_DIR}/packaging/macos/Info.plist.in)
  if(APPLE)
    configure_file(resources/cycler/icon.icns ${CMAKE_CURRENT_BINARY_DIR}/LibreCycler.icns COPYONLY)
    target_sources(librecycler PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/LibreCycler.icns)
    set_source_files_properties(${CMAKE_CURRENT_BINARY_DIR}/LibreCycler.icns PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
    configure_file(resources/icon.icns ${CMAKE_CURRENT_BINARY_DIR}/LibreEchem.icns COPYONLY)
    target_sources(libreechem PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/LibreEchem.icns)
    set_source_files_properties(${CMAKE_CURRENT_BINARY_DIR}/LibreEchem.icns PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
    configure_file(resources/icon.icns ${CMAKE_CURRENT_BINARY_DIR}/DTAConverter.icns COPYONLY)
    target_sources(dta-converter PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/DTAConverter.icns)
    set_source_files_properties(${CMAKE_CURRENT_BINARY_DIR}/DTAConverter.icns PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
  elseif(WIN32)
    set(ICON_FILE ${CMAKE_CURRENT_SOURCE_DIR}/resources/icon.ico)
    configure_file(packaging/windows/dta-converter.rc ${CMAKE_CURRENT_BINARY_DIR}/dta-converter.rc @ONLY)
    target_sources(dta-converter PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/dta-converter.rc)
    configure_file(packaging/windows/dta-converter.rc ${CMAKE_CURRENT_BINARY_DIR}/libreechem.rc @ONLY)
    target_sources(libreechem PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/libreechem.rc)
    set(ICON_FILE ${CMAKE_CURRENT_SOURCE_DIR}/resources/cycler/icon.ico)
    configure_file(packaging/windows/dta-converter.rc ${CMAKE_CURRENT_BINARY_DIR}/librecycler.rc @ONLY)
    target_sources(librecycler PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/librecycler.rc)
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
    install(TARGETS libreechem BUNDLE DESTINATION .)
    install(TARGETS echemcheck RUNTIME DESTINATION LibreEchem.app/Contents/MacOS)
    install(TARGETS librecycler BUNDLE DESTINATION .)
    install(TARGETS librecycler-cli RUNTIME DESTINATION LibreCycler.app/Contents/MacOS)
  else()
    install(TARGETS dtaconvert RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
  endif()
else()
  # two packages: dta-converter (the converter) and libreechem (the program, its checker and the USB rule)
  install(TARGETS dtaconvert RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR} COMPONENT converter)
  install(TARGETS echemcheck RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR} COMPONENT libreechem)
  install(TARGETS g1010run RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR} COMPONENT libreechem)
  install(FILES packaging/linux/60-libreechem.rules packaging/linux/60-libreechem-thermometer.rules DESTINATION lib/udev/rules.d COMPONENT libreechem)
  # (the same rule under another name: two packages must not own one file)
  install(FILES packaging/linux/60-librecycler-thermometer.rules DESTINATION lib/udev/rules.d COMPONENT librecycler)
  if(LIBREECHEM_GUI)
    install(TARGETS dta-converter RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR} COMPONENT converter)
    install(FILES packaging/linux/io.github.ohlincha.dtaconverter.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications COMPONENT converter)
    install(TARGETS libreechem RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR} COMPONENT libreechem)
    install(FILES packaging/linux/io.github.ohlincha.libreechem.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications COMPONENT libreechem)
    install(TARGETS librecycler librecycler-cli RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR} COMPONENT librecycler)
    install(FILES packaging/linux/io.github.ohlincha.librecycler.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications COMPONENT librecycler)
    foreach(id dtaconverter libreechem librecycler)
      set(comp converter)
      if(id STREQUAL "libreechem" OR id STREQUAL "librecycler")
        set(comp ${id})
      endif()
      set(icondir resources)
      if(id STREQUAL "librecycler")
        set(icondir resources/cycler)
      endif()
      install(FILES ${icondir}/icon.png DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/256x256/apps
              RENAME io.github.ohlincha.${id}.png COMPONENT ${comp})
      install(FILES ${icondir}/icon.svg DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps
              RENAME io.github.ohlincha.${id}.svg COMPONENT ${comp})
    endforeach()
  endif()
  install(FILES LICENSE DESTINATION ${CMAKE_INSTALL_DATADIR}/doc/dta-converter RENAME copyright COMPONENT converter)
  install(FILES LICENSE DESTINATION ${CMAKE_INSTALL_DATADIR}/doc/libreechem RENAME copyright COMPONENT libreechem)
  install(FILES LICENSE DESTINATION ${CMAKE_INSTALL_DATADIR}/doc/librecycler RENAME copyright COMPONENT librecycler)

  set(CPACK_GENERATOR DEB)
  set(CPACK_PACKAGE_NAME libreechem)
  set(CPACK_DEB_COMPONENT_INSTALL ON)
  set(CPACK_COMPONENTS_ALL converter libreechem librecycler)
  set(CPACK_DEBIAN_LIBRECYCLER_PACKAGE_NAME librecycler)
  set(CPACK_DEBIAN_LIBRECYCLER_DESCRIPTION "Battery cycling: capacity, efficiency, fade and dQ/dV with checks\nReads Neware BTS files (.nda, .ndax) and its own records; capacity and coulombic efficiency per cycle,\nretention and fade, rate tests, interruptions, voltage profiles and dQ/dV, with a simulated cell.\nListens to a running Neware cycler's network traffic (read-only capture through libpcap).")
  # libpcap is loaded at run time for listening (capture permission: setcap, see the help)
  set(CPACK_DEBIAN_LIBRECYCLER_PACKAGE_RECOMMENDS "qt6-wayland, libpcap0.8t64 | libpcap0.8")
  set(CPACK_DEBIAN_CONVERTER_PACKAGE_NAME dta-converter)
  set(CPACK_DEBIAN_LIBREECHEM_PACKAGE_NAME libreechem)
  set(CPACK_DEBIAN_CONVERTER_DESCRIPTION "Gamry potentiostat data files (.DTA) to Excel and CSV\nConverts Gamry .DTA files (impedance, CV, chronoamperometry, ...) to Excel workbooks and CSV files:\nevery setting in words, one sheet per data table, units in the column titles.")
  set(CPACK_DEBIAN_LIBREECHEM_DESCRIPTION "Electrochemistry: measurement and analysis with checks\nImpedance fits, conductivity, MacMullin number, transference number (Bruce-Vincent), stability window\nand cyclic voltammetry from Gamry .DTA or CSV files, each result checked before it can be reported.\nMeasures with the built-in simulator; Gamry Interface 1010E control is being added.")
  set(CPACK_PACKAGE_VENDOR "LibreEchem contributors")
  set(CPACK_PACKAGE_CONTACT "LibreEchem contributors <https://github.com/ohlincha/libreechem/issues>")
  # each package's summary is the first line of its CPACK_DEBIAN_<COMPONENT>_DESCRIPTION (no shared summary: CPack
  # would put it in front of both)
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
