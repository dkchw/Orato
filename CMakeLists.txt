cmake_minimum_required(VERSION 3.16)
project(orato VERSION 3.0.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC ON)

find_package(Qt6 REQUIRED COMPONENTS
    Core
    Gui
    Widgets
    Multimedia
    Network
    Svg
)

# Optional Qt6::WebSockets for cloud realtime adapters (Sophon & Soniox)
find_package(Qt6 QUIET COMPONENTS WebSockets)
option(ORATO_ENABLE_CLOUD "Enable optional WebSocket cloud providers (Sophon, Soniox)" ${Qt6WebSockets_FOUND})
option(ORATO_BUILD_TESTS "Build Orato v2 automated tests (Qt6::Test)" ON)

if(ORATO_ENABLE_CLOUD)
    find_package(Qt6 REQUIRED COMPONENTS WebSockets)
    message(STATUS "Orato cloud WebSocket adapters: ENABLED")
else()
    message(STATUS "Orato cloud WebSocket adapters: DISABLED (offline/local-only build)")
endif()

# -----------------------------------------------------------------------------
# Whisper.cpp integration
# -----------------------------------------------------------------------------
set(WHISPER_BUILD_TESTS OFF CACHE BOOL "Do not build tests" FORCE)
set(WHISPER_BUILD_EXAMPLES OFF CACHE BOOL "Do not build examples" FORCE)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "Build static library" FORCE)

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/whisper.cpp/CMakeLists.txt")
    message(STATUS "Using vendored whisper.cpp from third_party/whisper.cpp")
    add_subdirectory(third_party/whisper.cpp EXCLUDE_FROM_ALL)
else()
    message(STATUS "Fetching whisper.cpp via FetchContent...")
    include(FetchContent)
    FetchContent_Declare(
        whisper
        GIT_REPOSITORY https://github.com/ggerganov/whisper.cpp.git
        GIT_TAG master
    )
    FetchContent_MakeAvailable(whisper)
endif()

# -----------------------------------------------------------------------------
# Orato v2 Core Static Library (shared identically by app and test suite!)
# -----------------------------------------------------------------------------
set(V2_CORE_SOURCES
    src/models/SessionData.h
    src/audio/AudioUtils.h
    src/audio/AudioUtils.cpp
    src/audio/LiveVoiceOutput.h
    src/audio/LiveVoiceOutput.cpp
    src/settings/AppSettings.h
    src/settings/AppSettings.cpp
    src/session/SessionManager.h
    src/session/SessionManager.cpp
    src/conversation/ConversationTypes.h
    src/conversation/ConversationTypes.cpp
    src/conversation/SecurityUtils.h
    src/conversation/SecurityUtils.cpp
    src/conversation/TrackWriter.h
    src/conversation/TrackWriter.cpp
    src/conversation/AudioFanout.h
    src/conversation/AudioFanout.cpp
    src/conversation/TimelineIndex.h
    src/conversation/TimelineIndex.cpp
    src/conversation/PlayoutTracker.h
    src/conversation/PlayoutTracker.cpp
    src/conversation/BudgetController.h
    src/conversation/BudgetController.cpp
    src/conversation/ResourceMonitor.h
    src/conversation/ResourceMonitor.cpp
    src/conversation/ConversationPlayer.h
    src/conversation/ConversationPlayer.cpp
    src/conversation/SessionExporter.h
    src/conversation/SessionExporter.cpp
    src/conversation/ConversationController.h
    src/conversation/ConversationController.cpp
    src/conversation/SophonClient.h
    src/conversation/SophonClient.cpp
    src/conversation/SonioxClient.h
    src/conversation/SonioxClient.cpp
    src/conversation/OpenRouterClient.h
    src/conversation/OpenRouterClient.cpp
    src/conversation/OpenRouterSttClient.h
    src/conversation/OpenRouterSttClient.cpp
)

add_library(orato_v2_core STATIC ${V2_CORE_SOURCES})

target_include_directories(orato_v2_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_link_libraries(orato_v2_core PUBLIC
    Qt6::Core
    Qt6::Gui
    Qt6::Multimedia
    Qt6::Network
)

if(ORATO_ENABLE_CLOUD)
    target_compile_definitions(orato_v2_core PUBLIC ORATO_HAS_CLOUD=1)
    target_link_libraries(orato_v2_core PUBLIC Qt6::WebSockets)
else()
    target_compile_definitions(orato_v2_core PUBLIC ORATO_HAS_CLOUD=0)
endif()

# -----------------------------------------------------------------------------
# Application Sources
# -----------------------------------------------------------------------------
set(APP_LIB_SOURCES
    src/MainWindow.h
    src/MainWindow.cpp
    src/audio/AudioRecorder.h
    src/audio/AudioRecorder.cpp
    src/audio/AudioPlayer.h
    src/audio/AudioPlayer.cpp
    src/whisper/WhisperEngine.h
    src/whisper/WhisperEngine.cpp
    src/whisper/ModelManager.h
    src/whisper/ModelManager.cpp
    src/tts/PocketTTSEngine.h
    src/tts/PocketTTSEngine.cpp
    src/widgets/AudioLevelMeter.h
    src/widgets/AudioLevelMeter.cpp
    src/widgets/WaveformWidget.h
    src/widgets/WaveformWidget.cpp
    src/widgets/SentenceListView.h
    src/widgets/SentenceListView.cpp
    src/widgets/MarkdownNoteEditor.h
    src/widgets/MarkdownNoteEditor.cpp
    src/widgets/ModelManagerDialog.h
    src/widgets/ModelManagerDialog.cpp
    src/widgets/ConfigDialog.h
    src/widgets/ConfigDialog.cpp
    src/widgets/SessionItemDelegate.h
    src/widgets/SessionItemDelegate.cpp
    src/widgets/FlowLayout.h
    src/widgets/FlowLayout.cpp
    src/widgets/SessionControlBar.h
    src/widgets/SessionControlBar.cpp
    src/widgets/DualWaveformWidget.h
    src/widgets/DualWaveformWidget.cpp
    src/widgets/ChatView.h
    src/widgets/ChatView.cpp
    src/widgets/ConversationDialogs.h
    src/widgets/ConversationDialogs.cpp
    src/widgets/ConversationWorkspaceWidget.h
    src/widgets/ConversationWorkspaceWidget.cpp
    resources/resources.qrc
)

add_executable(orato src/main.cpp ${APP_LIB_SOURCES})

target_include_directories(orato PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/whisper.cpp/include
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/whisper.cpp/ggml/include
)

target_link_libraries(orato PRIVATE
    orato_v2_core
    whisper
    Qt6::Widgets
    Qt6::Svg
)

install(TARGETS orato DESTINATION bin)
install(FILES orato.desktop DESTINATION share/applications)
install(FILES resources/icons/orato.png DESTINATION share/pixmaps)
foreach(SIZE 16 32 48 64 128 256 512)
    install(FILES resources/icons/orato-${SIZE}.png DESTINATION share/icons/hicolor/${SIZE}x${SIZE}/apps RENAME orato.png)
endforeach()

# -----------------------------------------------------------------------------
# Automated Tests (Qt6::Test)
# -----------------------------------------------------------------------------
if(ORATO_BUILD_TESTS)
    find_package(Qt6 QUIET COMPONENTS Test)
    if(Qt6Test_FOUND)
        enable_testing()
        add_executable(test_orato_v2
            tests/test_orato_v2.cpp
            src/widgets/FlowLayout.h
            src/widgets/FlowLayout.cpp
            src/widgets/ChatView.h
            src/widgets/ChatView.cpp
            src/widgets/DualWaveformWidget.h
            src/widgets/DualWaveformWidget.cpp
            src/widgets/SessionControlBar.h
            src/widgets/SessionControlBar.cpp
            src/widgets/ConversationDialogs.h
            src/widgets/ConversationDialogs.cpp
            src/widgets/ConversationWorkspaceWidget.h
            src/widgets/ConversationWorkspaceWidget.cpp
        )
        target_link_libraries(test_orato_v2 PRIVATE
            orato_v2_core
            Qt6::Widgets
            Qt6::Test
        )
        if(ORATO_ENABLE_CLOUD)
            target_link_libraries(test_orato_v2 PRIVATE Qt6::WebSockets)
        endif()
        add_test(NAME orato_v2_suite COMMAND test_orato_v2)
        set_tests_properties(orato_v2_suite PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

        add_executable(test_orato_v4_window
            tests/test_orato_v4_window.cpp
            ${APP_LIB_SOURCES}
        )
        target_include_directories(test_orato_v4_window PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src
            ${CMAKE_CURRENT_SOURCE_DIR}/third_party/whisper.cpp/include
            ${CMAKE_CURRENT_SOURCE_DIR}/third_party/whisper.cpp/ggml/include
        )
        target_link_libraries(test_orato_v4_window PRIVATE
            orato_v2_core
            whisper
            Qt6::Widgets
            Qt6::Svg
            Qt6::Test
        )
        if(ORATO_ENABLE_CLOUD)
            target_link_libraries(test_orato_v4_window PRIVATE Qt6::WebSockets)
        endif()
        add_test(NAME orato_v4_window_suite COMMAND test_orato_v4_window)
        set_tests_properties(orato_v4_window_suite PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    else()
        message(STATUS "Qt6::Test not found; skipping automated tests.")
    endif()
endif()
