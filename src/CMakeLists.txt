configure_file(core/version.h.in ${CMAKE_CURRENT_BINARY_DIR}/generated/core/version.h @ONLY)

# Platform-independent code shared by the app and the tests.
add_library(porthole_core STATIC
    core/secure_link.c
    core/config.c
    core/metrics.c
    core/host.c
    core/mdns_name.c
    control/keyboard.c
    control/input.c
    control/connection_policy.c
    control/mouse_input.c
    control/gesture.c
    control/abs_pointer.c
    control/rotation_lock.c
    control/pointer.c
    control/scroll.c
    control/setup.c
    core/log.c
    hid/hid_reports.c
    video/crop.c
    video/scrollbar.c
    video/cursor.c
    video/codecs.c
    audio/sync.c
    control/paste.c
    security/gate.c
    session/devices.c
    session/check.c
    media/snip.c
    touch/wda.c
    ui/placement.c
    ui/tray.c
    files/picture_hash.c
    files/pull.c
    files/clip.c
    files/digest.c
    files/paired_phones.c
    files/apns.c
    files/history.c
    broadcast/screen.c
    files/inbox.c
    files/places.c
    usb/packet.c
    usb/switch.c
    usb/winusb.c
    usb/capture.c
    usb/sample.c
)
target_include_directories(porthole_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_BINARY_DIR}/generated
)
if(UNIX)
    find_package(Threads REQUIRED)
    # The companion listeners and the legacy AirPlay receiver share these dependencies.
    target_link_libraries(porthole_core PUBLIC m Threads::Threads ${CMAKE_DL_LIBS})
endif()
if(WIN32)
    # Sockets, LAN address, and Windows 10 DNS-SD for the iPhone links in core.
    find_package(Threads REQUIRED)
    target_compile_definitions(porthole_core PUBLIC _WIN32_WINNT=0x0A00)
    target_link_libraries(porthole_core PUBLIC Threads::Threads ws2_32 iphlpapi dnsapi shell32 ole32 uuid winhttp crypt32)
endif()
find_package(OpenSSL 1.1.1 REQUIRED)
target_link_libraries(porthole_core PUBLIC OpenSSL::SSL OpenSSL::Crypto)
porthole_set_warnings(porthole_core)

find_package(PkgConfig QUIET)
if(PKG_CONFIG_FOUND)
    pkg_check_modules(LIBUSB QUIET IMPORTED_TARGET libusb-1.0)
endif()
if(TARGET PkgConfig::LIBUSB)
    target_compile_definitions(porthole_core PUBLIC PH_USB_HAVE_LIBUSB=1)
    target_link_libraries(porthole_core PUBLIC PkgConfig::LIBUSB)
endif()

add_executable(porthole main.c)
if(WIN32)
    set(porthole_resource "${CMAKE_CURRENT_BINARY_DIR}/generated/porthole.rc")
    set(porthole_manifest "${CMAKE_CURRENT_BINARY_DIR}/generated/porthole.manifest")
    set(porthole_revision_header "${CMAKE_CURRENT_BINARY_DIR}/generated/porthole_revision.h")
    set(porthole_icon "${PROJECT_SOURCE_DIR}/branding/porthole/app-icons/desktop/porthole.ico")
    find_package(Git QUIET)
    add_custom_target(porthole_windows_revision
        COMMAND "${CMAKE_COMMAND}" "-DGIT_EXECUTABLE=${GIT_EXECUTABLE}"
            "-DSOURCE_DIR=${PROJECT_SOURCE_DIR}" "-DREVISION_HEADER=${porthole_revision_header}"
            -P "${PROJECT_SOURCE_DIR}/cmake/WindowsSourceRevision.cmake"
        BYPRODUCTS "${porthole_revision_header}"
        VERBATIM)
    add_dependencies(porthole porthole_windows_revision)
    set(PORTHOLE_EXPLORER_PUBLISHER "" CACHE STRING "Certificate subject for the optional Windows Explorer identity package")
    set(porthole_msix_identity "")
    if(PORTHOLE_WITH_AIRPLAY AND PORTHOLE_EXPLORER_PUBLISHER)
        string(REPLACE "&" "&amp;" explorer_publisher "${PORTHOLE_EXPLORER_PUBLISHER}")
        string(REPLACE "\"" "&quot;" explorer_publisher "${explorer_publisher}")
        string(REPLACE "<" "&lt;" explorer_publisher "${explorer_publisher}")
        math(EXPR explorer_major "${PROJECT_VERSION_MAJOR} + 1")
        set(porthole_msix_identity
            "<msix xmlns=\"urn:schemas-microsoft-com:msix.v1\" publisher=\"${explorer_publisher}\" packageName=\"Porthole.Explorer\" applicationId=\"Porthole\"/>")
        configure_file("${PROJECT_SOURCE_DIR}/packaging/windows/explorer/AppxManifest.xml.in"
                       "${CMAKE_CURRENT_BINARY_DIR}/explorer/AppxManifest.xml" @ONLY)
    endif()
    configure_file(ui/windows.manifest.in "${porthole_manifest}" @ONLY)
    configure_file(ui/windows.rc.in "${porthole_resource}" @ONLY)
    set_source_files_properties("${porthole_resource}" PROPERTIES
        OBJECT_DEPENDS "${porthole_icon};${porthole_manifest};${porthole_revision_header}")
    target_sources(porthole PRIVATE "${porthole_resource}")
endif()
target_link_libraries(porthole PRIVATE porthole_core)
porthole_set_warnings(porthole)

if(PORTHOLE_WITH_AIRPLAY)
    # The full app: AirPlay receiver -> FFmpeg decoder -> SDL2 window.
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(SDL2 REQUIRED IMPORTED_TARGET sdl2)
    pkg_check_modules(FREETYPE REQUIRED IMPORTED_TARGET freetype2)
    pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET libavcodec libavutil libswscale libswresample libavformat)
    find_package(Threads REQUIRED)

    add_library(porthole_app STATIC
        app.c
        airplay/receiver.c
        audio/player.c
        hid/link.c
        ui/window.c
        ui/display_scale.c
        ui/control_icons.c
        ui/drawing.c
        ui/workspace.c
        ui/clipboard_preview.c
        ui/text.c
        ui/drag_ghost.c
        ui/transfer_card.c
        ui/wintray.c
        ui/generated/brand_art.c
        ui/generated/app_icon.c
        ui/chrome.c
        video/decoder.c
        media/shot.c
        media/ocr.c
        media/record.c
        files/origin.c
        files/hostclip.c
        files/winclip.c
        files/xdnd.c
        files/thumbs.c
        control/paste_sdl.c
        touch/wda_net.c
        polish/runtime.c
    )
    target_link_libraries(porthole_app PUBLIC
        porthole_core
        porthole_airplay_core
        PkgConfig::SDL2
        PkgConfig::FREETYPE
        PkgConfig::FFMPEG
        OpenSSL::Crypto
        Threads::Threads
    )
    if(WIN32)
        target_sources(porthole_app PRIVATE ui/accessibility.c files/explorer_share.c files/explorer_menu.c)
        target_link_libraries(porthole_app PUBLIC ws2_32 shell32 advapi32 oleacc oleaut32 comctl32 dwmapi)
        add_library(porthole-explorer MODULE files/explorer_command.cpp files/explorer_menu.c files/explorer_command.def)
        set_target_properties(porthole-explorer PROPERTIES PREFIX "")
        target_compile_features(porthole-explorer PRIVATE cxx_std_17)
        target_include_directories(porthole-explorer PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
        target_compile_definitions(porthole-explorer PRIVATE _WIN32_WINNT=0x0A00)
        target_link_libraries(porthole-explorer PRIVATE advapi32 ole32 shlwapi uuid)
        if(MINGW)
            target_link_options(porthole-explorer PRIVATE -static)
        endif()
        add_dependencies(porthole porthole-explorer)
    endif()
    if(UNIX AND NOT APPLE)
        pkg_check_modules(FONTCONFIG QUIET IMPORTED_TARGET fontconfig)
        if(FONTCONFIG_FOUND)
            target_compile_definitions(porthole_app PRIVATE PH_HAVE_FONTCONFIG=1)
            target_link_libraries(porthole_app PUBLIC PkgConfig::FONTCONFIG)
        endif()
        pkg_check_modules(ATK_BRIDGE QUIET IMPORTED_TARGET atk atk-bridge-2.0)
        if(ATK_BRIDGE_FOUND)
            target_compile_definitions(porthole_app PRIVATE PH_HAVE_ATK=1)
            target_sources(porthole_app PRIVATE ui/accessibility_linux.c)
            target_link_libraries(porthole_app PUBLIC PkgConfig::ATK_BRIDGE)
        endif()
        find_package(X11)
        if(X11_FOUND)
            target_compile_definitions(porthole_app PRIVATE PH_HAVE_X11=1)
            target_link_libraries(porthole_app PUBLIC X11::X11)
            if(TARGET X11::Xext)
                target_compile_definitions(porthole_app PRIVATE PH_HAVE_XSHAPE=1)
                target_link_libraries(porthole_app PUBLIC X11::Xext)
            endif()
        endif()
    endif()
    porthole_set_warnings(porthole_app)

    # Nayuki's QR library. Its own warnings stay off this project's -Werror set.
    add_library(qrcodegen STATIC ui/vendor/qrcodegen.c)
    target_include_directories(qrcodegen PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
    if(MSVC)
        target_compile_options(qrcodegen PRIVATE /w)
    else()
        target_compile_options(qrcodegen PRIVATE -w)
    endif()
    target_link_libraries(porthole_app PUBLIC qrcodegen)

    target_link_libraries(porthole PRIVATE porthole_app)
    target_compile_definitions(porthole PRIVATE PORTHOLE_HAVE_AIRPLAY=1)
    if(WIN32)
        include(WinRtHelper)
    else()
        target_compile_definitions(porthole PRIVATE
            PORTHOLE_BLE_HELPER="${PROJECT_SOURCE_DIR}/helpers/ble-bluez/porthole_ble.py")
        if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
            include(GNUInstallDirs)
            file(RELATIVE_PATH _installed_helper "${CMAKE_INSTALL_FULL_BINDIR}"
                "${CMAKE_INSTALL_FULL_LIBEXECDIR}/porthole/porthole_ble.py")
            target_compile_definitions(porthole PRIVATE
                PORTHOLE_INSTALLED_BLE_HELPER="${_installed_helper}")
        endif()
    endif()
endif()

if(MINGW)
    # Ship a self-contained .exe: no dependency on MinGW's libgcc DLL.
    target_link_options(porthole PRIVATE -static-libgcc)
endif()
