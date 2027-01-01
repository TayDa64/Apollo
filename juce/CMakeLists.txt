# ==============================================================================
# Multimodal AI Music Generator - JUCE Application
# ==============================================================================
#
# Build Instructions:
#   mkdir build && cd build
#   cmake .. -DJUCE_DIR="path/to/JUCE"
#   cmake --build . --config Release
#
# Or with Visual Studio:
#   cmake .. -G "Visual Studio 17 2022" -DJUCE_DIR="path/to/JUCE"
#   Open build/MultimodalMusicGen.sln
#
# ==============================================================================

cmake_minimum_required(VERSION 3.22)

# Project definition
project(MultimodalMusicGen
    VERSION 2.0.0
    DESCRIPTION "Apollo - Neural-First AI Music Generation Workstation"
    LANGUAGES CXX
)

# C++ Standard
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# ==============================================================================
# JUCE Configuration
# ==============================================================================

# Allow user to specify JUCE path
set(JUCE_DIR "" CACHE PATH "Path to JUCE framework directory")

# Try to find JUCE in common locations if not specified
if(NOT JUCE_DIR)
    # Check common installation paths
    set(JUCE_SEARCH_PATHS
        "C:/JUCE"
        "$ENV{USERPROFILE}/JUCE"
        "$ENV{PROGRAMFILES}/JUCE"
        "${CMAKE_CURRENT_SOURCE_DIR}/../JUCE"
        "${CMAKE_CURRENT_SOURCE_DIR}/../../JUCE"
    )
    
    foreach(SEARCH_PATH ${JUCE_SEARCH_PATHS})
        if(EXISTS "${SEARCH_PATH}/modules/juce_core/juce_core.h")
            set(JUCE_DIR "${SEARCH_PATH}")
            message(STATUS "Found JUCE at: ${JUCE_DIR}")
            break()
        endif()
    endforeach()
endif()

# Verify JUCE was found
if(NOT JUCE_DIR OR NOT EXISTS "${JUCE_DIR}/modules/juce_core/juce_core.h")
    message(FATAL_ERROR 
        "JUCE not found! Please specify JUCE location:\n"
        "  cmake .. -DJUCE_DIR=\"path/to/JUCE\"\n"
        "Or install JUCE from: https://juce.com/get-juce/download"
    )
endif()

# Add JUCE to the project
add_subdirectory(${JUCE_DIR} ${CMAKE_BINARY_DIR}/JUCE EXCLUDE_FROM_ALL)

# ==============================================================================
# Application Target
# ==============================================================================

juce_add_gui_app(MultimodalMusicGen
    # Application identity
    PRODUCT_NAME "Apollo"
    COMPANY_NAME "Apollo Audio"
    BUNDLE_ID "com.apollo.musicgen"
    
    # Version
    VERSION "${PROJECT_VERSION}"
    
    # Application icon (transparent 3x3 equalizer dashes with darker matching outlines)
    ICON_BIG "${CMAKE_CURRENT_SOURCE_DIR}/Resources/ApolloIcon_Big.png"
    ICON_SMALL "${CMAKE_CURRENT_SOURCE_DIR}/Resources/ApolloIcon_Small.png"
    
    # Plugin characteristics (for future VST3 support)
    PLUGIN_MANUFACTURER_CODE Mmag
    PLUGIN_CODE Mmgn
    
    # App characteristics
    NEEDS_MIDI_INPUT TRUE
    NEEDS_MIDI_OUTPUT TRUE
    NEEDS_WEBVIEW2 TRUE
    IS_SYNTH FALSE
    EDITOR_WANTS_KEYBOARD_FOCUS TRUE
    
    # Document handling
    DOCUMENT_EXTENSIONS "mmg"
)

# ==============================================================================
# Source Files
# ==============================================================================

target_sources(MultimodalMusicGen PRIVATE
    # Application entry point
    Source/Main.cpp
    
    # Main window and component
    Source/MainComponent.cpp
    Source/MainComponent.h
    
    # Application state
    Source/Application/AppState.cpp
    Source/Application/AppState.h
    Source/Application/AppConfig.h
    Source/Application/SponsorFeedTypes.h
    
    # Project Management
    Source/Project/ProjectState.cpp
    Source/Project/ProjectState.h
    Source/Project/AgentThreadState.cpp
    Source/Project/AgentThreadState.h
    Source/Project/DawToolExecutor.cpp
    Source/Project/DawToolExecutor.h
    
    # Audio Engine
    Source/Audio/AudioEngine.cpp
    Source/Audio/AudioEngine.h
    Source/Audio/ApolloAnalogSynth.cpp
    Source/Audio/ApolloAnalogSynth.h
    Source/Audio/HybridInstrument.cpp
    Source/Audio/HybridInstrument.h
    Source/Audio/HostedPluginInstrument.cpp
    Source/Audio/HostedPluginInstrument.h
    Source/Audio/PluginHostManager.cpp
    Source/Audio/PluginHostManager.h
    Source/Audio/InstrumentCatalog.cpp
    Source/Audio/InstrumentCatalog.h
    Source/Audio/AudioTrackEngine.cpp
    Source/Audio/AudioTrackEngine.h
    Source/Audio/StemLoudnessAnalyzer.h
    Source/Audio/IndependentAudioInput.cpp
    Source/Audio/IndependentAudioInput.h
    Source/Audio/MidiPlayer.cpp
    Source/Audio/MidiPlayer.h
    Source/Audio/SimpleSynthVoice.h
    Source/Audio/ExpansionInstrumentLoader.cpp
    Source/Audio/ExpansionInstrumentLoader.h
    Source/Audio/MpcPadSampler.cpp
    Source/Audio/MpcPadSampler.h
    Source/Audio/MpcSampleChopper.cpp
    Source/Audio/MpcSampleChopper.h
    Source/Audio/MpcSampleCaptureEngine.cpp
    Source/Audio/MpcSampleCaptureEngine.h
    Source/Audio/MpcNoteRepeatEngine.cpp
    Source/Audio/MpcNoteRepeatEngine.h
    Source/Audio/AkaiMpcController.cpp
    Source/Audio/AkaiMpcController.h
    Source/Audio/SamplerInstrument.cpp
    Source/Audio/SamplerInstrument.h
    
    # Soundfont Support (SF2/SFZ)
    Source/Audio/SF2Instrument.cpp
    Source/Audio/SF2Instrument.h
    Source/Audio/SFZParser.cpp
    Source/Audio/SFZParser.h
    Source/Audio/SFZInstrument.cpp
    Source/Audio/SFZInstrument.h
    
    # Audio Processors & Mixer
    Source/Audio/Processors/ProcessorBase.h
    Source/Audio/Processors/GainProcessor.cpp
    Source/Audio/Processors/GainProcessor.h
    Source/Audio/Processors/PanProcessor.cpp
    Source/Audio/Processors/PanProcessor.h
    Source/Audio/Processors/MSProcessor.cpp
    Source/Audio/Processors/MSProcessor.h
    Source/Audio/Processors/ClipperProcessor.h
    Source/Audio/Processors/TransientShaperProcessor.h
    Source/Audio/Processors/MultibandProcessor.h
    Source/Audio/Processors/TonalBalanceEQProcessor.cpp
    Source/Audio/Processors/TonalBalanceEQProcessor.h
    Source/Audio/TonalBalanceAnalyzer.cpp
    Source/Audio/TonalBalanceAnalyzer.h
    Source/Audio/WasapiLoopbackCapture.cpp
    Source/Audio/WasapiLoopbackCapture.h
    Source/Audio/MixerGraph.cpp
    Source/Audio/MixerGraph.h

    # Communication with Python backend
    Source/Communication/AgentBridgeClient.cpp
    Source/Communication/AgentBridgeClient.h
    Source/Communication/OSCBridge.cpp
    Source/Communication/OSCBridge.h
    Source/Communication/Messages.h
    Source/Communication/PythonManager.cpp
    Source/Communication/PythonManager.h
    
    # UI Components (placeholders for now)
    Source/UI/TransportComponent.cpp
    Source/UI/TransportComponent.h
    Source/UI/PromptPanel.cpp
    Source/UI/PromptPanel.h
    Source/UI/Agent/AgentTypes.h
    Source/UI/Agent/AgentSettingsDialog.cpp
    Source/UI/Agent/AgentSettingsDialog.h
    Source/UI/Browser/StudioBrowserComponent.cpp
    Source/UI/Browser/StudioBrowserComponent.h
    Source/UI/ProgressOverlay.cpp
    Source/UI/ProgressOverlay.h
    Source/UI/RecentFilesPanel.cpp
    Source/UI/RecentFilesPanel.h
    Source/UI/TimelineComponent.cpp
    Source/UI/TimelineComponent.h
    Source/UI/AudioSettingsDialog.cpp
    Source/UI/AudioSettingsDialog.h
    Source/UI/VisualizationPanel.cpp
    Source/UI/VisualizationPanel.h
    Source/UI/ApolloSynthInspector.cpp
    Source/UI/ApolloSynthInspector.h
    Source/UI/GrandInstrumentDesignerComponent.cpp
    Source/UI/GrandInstrumentDesignerComponent.h
    Source/UI/AudioStemInspector.cpp
    Source/UI/AudioStemInspector.h
    Source/UI/TrackDeviceStrip.cpp
    Source/UI/TrackDeviceStrip.h
    
    # Mixer UI
    Source/UI/Mixer/MixerFaderLaw.h
    Source/UI/Mixer/LevelMeter.cpp
    Source/UI/Mixer/LevelMeter.h
    Source/UI/Mixer/ChannelStrip.cpp
    Source/UI/Mixer/ChannelStrip.h
    Source/UI/Mixer/MasterChannelStrip.cpp
    Source/UI/Mixer/MasterChannelStrip.h
    Source/UI/Mixer/MixerComponent.cpp
    Source/UI/Mixer/MixerComponent.h
    
    # Track List (DAW-style arrangement view)
    Source/UI/TrackList/TrackHeaderComponent.cpp
    Source/UI/TrackList/TrackHeaderComponent.h
    Source/UI/TrackList/ArrangementView.cpp
    Source/UI/TrackList/ArrangementView.h

    # NB Phase 2: Genre-aware UI Components
    Source/UI/GenreSelector.cpp
    Source/UI/GenreSelector.h
    Source/UI/InstrumentBrowserPanel.cpp
    Source/UI/InstrumentBrowserPanel.h
    Source/UI/FXChainPanel.cpp
    Source/UI/FXChainPanel.h
    Source/UI/ExpansionBrowserPanel.cpp
    Source/UI/ExpansionBrowserPanel.h
    Source/UI/TakeLaneComponent.cpp
    Source/UI/TakeLaneComponent.h
    Source/UI/PromptHistoryManager.cpp
    Source/UI/PromptHistoryManager.h

    # Phase 5.2 Controls UI
    Source/UI/ControlsPanel.cpp
    Source/UI/ControlsPanel.h
    Source/UI/ControlsWindow.cpp
    Source/UI/ControlsWindow.h

    Source/UI/FloatingToolWindow.cpp
    Source/UI/FloatingToolWindow.h
    
    # Mastering Suite (8 Masterclass Processors)
    Source/UI/Mastering/MasteringSuitePanel.cpp
    Source/UI/Mastering/MasteringSuitePanel.h
    
    # Visualization Components
    Source/UI/Visualization/PianoRollComponent.cpp
    Source/UI/Visualization/PianoRollComponent.h
    Source/UI/Visualization/MpcPadDeckComponent.cpp
    Source/UI/Visualization/MpcPadDeckComponent.h
    Source/UI/Visualization/MpcSampleChopComponent.cpp
    Source/UI/Visualization/MpcSampleChopComponent.h
    Source/UI/Visualization/WaveformComponent.cpp
    Source/UI/Visualization/WaveformComponent.h
    Source/UI/Visualization/SpectrumComponent.cpp
    Source/UI/Visualization/SpectrumComponent.h
    Source/UI/Visualization/GenreTheme.h
    
    # Look and Feel
    Source/UI/Theme/AppLookAndFeel.cpp
    Source/UI/Theme/AppLookAndFeel.h
    Source/UI/Theme/ColourScheme.h
    Source/UI/Theme/ThemeManager.h
    Source/UI/Theme/LayoutConstants.h
    Source/UI/Theme/ScientificNomenclature.h
)

# ==============================================================================
# JUCE Module Dependencies
# ==============================================================================

target_link_libraries(MultimodalMusicGen
    PRIVATE
        # Core modules
        juce::juce_core
        juce::juce_events
        juce::juce_data_structures
        
        # Audio modules
        juce::juce_audio_basics
        juce::juce_audio_devices
        juce::juce_audio_formats
        juce::juce_audio_processors
        juce::juce_audio_utils
        
        # DSP module (for FFT spectrum analysis)
        juce::juce_dsp
        
        # GUI modules
        juce::juce_graphics
        juce::juce_gui_basics
        juce::juce_gui_extra
        
        # Network (for OSC)
        juce::juce_osc
        
    PUBLIC
        # Recommended flags
        juce::juce_recommended_config_flags
        juce::juce_recommended_lto_flags
        juce::juce_recommended_warning_flags
)

# ==============================================================================
# Preprocessor Definitions
# ==============================================================================

target_compile_definitions(MultimodalMusicGen
    PRIVATE
        # JUCE configuration
        JUCE_WEB_BROWSER=1
        JUCE_USE_CURL=0
        JUCE_PLUGINHOST_VST3=1
        JUCE_VST3_CAN_REPLACE_VST2=0
        # Use stable GDI software renderer on Windows (avoids JUCE 8 Direct2D swapchain leaks/blank windows)
        JUCE_DIRECT2D=0
        
        # Application info
        JUCE_APPLICATION_NAME_STRING="$<TARGET_PROPERTY:MultimodalMusicGen,JUCE_PRODUCT_NAME>"
        JUCE_APPLICATION_VERSION_STRING="$<TARGET_PROPERTY:MultimodalMusicGen,JUCE_VERSION>"
        
        # OSC configuration
        JUCE_USE_OSC=1
        
        # Development flags
        $<$<CONFIG:Debug>:JUCE_DEBUG=1>
        $<$<CONFIG:Debug>:DEBUG=1>
        $<$<CONFIG:Release>:NDEBUG=1>
)

# ==============================================================================
# Include Directories
# ==============================================================================

target_include_directories(MultimodalMusicGen
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/Source
        ${CMAKE_CURRENT_SOURCE_DIR}/Source/Audio/External
)

# ==============================================================================
# Platform-Specific Configuration
# ==============================================================================

if(WIN32)
    # Windows-specific settings
    target_compile_definitions(MultimodalMusicGen PRIVATE
        _UNICODE
        UNICODE
        WIN32_LEAN_AND_MEAN
        JUCE_ASIO=1
        JUCE_USE_WIN_WEBVIEW2=1
        JUCE_USE_WIN_WEBVIEW2_WITH_STATIC_LINKING=1
    )
    if(MSVC)
        target_compile_options(MultimodalMusicGen PRIVATE /utf-8)
    endif()
    
    # Link Windows libraries
    target_link_libraries(MultimodalMusicGen PRIVATE
        ws2_32      # Winsock for OSC
        winmm       # Windows Multimedia
        version     # Version info
        ole32       # COM / WASAPI Loopback
    )
    
elseif(APPLE)
    # macOS-specific settings
    target_link_libraries(MultimodalMusicGen PRIVATE
        "-framework CoreAudio"
        "-framework CoreMIDI"
        "-framework AudioToolbox"
        "-framework Accelerate"
    )
    
elseif(UNIX)
    # Linux-specific settings
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(ALSA REQUIRED alsa)
    pkg_check_modules(FREETYPE2 REQUIRED freetype2)
    
    target_link_libraries(MultimodalMusicGen PRIVATE
        ${ALSA_LIBRARIES}
        ${FREETYPE2_LIBRARIES}
        pthread
        dl
    )
endif()

# ==============================================================================
# Copy Resources
# ==============================================================================

# Copy Python backend info for runtime
configure_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/../requirements.txt
    ${CMAKE_BINARY_DIR}/requirements.txt
    COPYONLY
)

# ==============================================================================
# Installation
# ==============================================================================

install(TARGETS MultimodalMusicGen
    RUNTIME DESTINATION bin
    BUNDLE DESTINATION .
)

# ==============================================================================
# Headless C++ Unit Tests (MPC Hardware Protocol & Ten-Key Numpad Mapping)
# ==============================================================================
juce_add_console_app(ApolloMpcHardwareTests
    PRODUCT_NAME "ApolloMpcHardwareTests"
)

target_sources(ApolloMpcHardwareTests PRIVATE
    tests/MpcHardwareAndNumpadTests.cpp
    Source/Audio/AkaiMpcController.cpp
    Source/Audio/AkaiMpcController.h
    Source/Audio/MpcPadSampler.cpp
    Source/Audio/MpcPadSampler.h
    Source/Audio/MpcSampleChopper.cpp
    Source/Audio/MpcSampleChopper.h
    Source/Audio/MpcNoteRepeatEngine.cpp
    Source/Audio/MpcNoteRepeatEngine.h
    Source/Audio/ExpansionInstrumentLoader.cpp
    Source/Audio/ExpansionInstrumentLoader.h
)

target_include_directories(ApolloMpcHardwareTests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/Source
)

target_link_libraries(ApolloMpcHardwareTests PRIVATE
    juce::juce_core
    juce::juce_data_structures
    juce::juce_events
    juce::juce_audio_basics
    juce::juce_audio_devices
    juce::juce_audio_formats
    PUBLIC
    juce::juce_recommended_config_flags
    juce::juce_recommended_warning_flags
)

target_compile_definitions(ApolloMpcHardwareTests PRIVATE
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_DIRECT2D=0
)

if(WIN32)
    target_compile_definitions(ApolloMpcHardwareTests PRIVATE _UNICODE UNICODE WIN32_LEAN_AND_MEAN)
    if(MSVC)
        target_compile_options(ApolloMpcHardwareTests PRIVATE /utf-8)
    endif()
    target_link_libraries(ApolloMpcHardwareTests PRIVATE winmm)
endif()

# ==============================================================================
# Headless C++ Unit Tests (Tonal Balance DSP, Dynamic EQ, Target Blender, WASAPI)
# ==============================================================================
juce_add_console_app(ApolloTonalBalanceTests
    PRODUCT_NAME "ApolloTonalBalanceTests"
)

target_sources(ApolloTonalBalanceTests PRIVATE
    tests/TonalBalanceTests.cpp
    Source/Audio/Processors/TonalBalanceEQProcessor.cpp
    Source/Audio/Processors/TonalBalanceEQProcessor.h
    Source/Audio/TonalBalanceAnalyzer.cpp
    Source/Audio/TonalBalanceAnalyzer.h
    Source/Audio/WasapiLoopbackCapture.cpp
    Source/Audio/WasapiLoopbackCapture.h
)

target_include_directories(ApolloTonalBalanceTests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/Source
)

target_link_libraries(ApolloTonalBalanceTests PRIVATE
    juce::juce_core
    juce::juce_data_structures
    juce::juce_events
    juce::juce_audio_basics
    juce::juce_audio_formats
    juce::juce_dsp
    PUBLIC
    juce::juce_recommended_config_flags
    juce::juce_recommended_warning_flags
)

target_compile_definitions(ApolloTonalBalanceTests PRIVATE
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_DIRECT2D=0
)

if(WIN32)
    target_compile_definitions(ApolloTonalBalanceTests PRIVATE _UNICODE UNICODE WIN32_LEAN_AND_MEAN)
    if(MSVC)
        target_compile_options(ApolloTonalBalanceTests PRIVATE /utf-8)
    endif()
    target_link_libraries(ApolloTonalBalanceTests PRIVATE ole32)
endif()

# ==============================================================================
# Headless C++ Unit Tests (Round 2 Part 2, Slice 2A: Sampler DSP, Chopper,
# Note Repeat, Swing/Gate/Quantize, Aftertouch/TouchStrip, 16-Level, XPM & ProjectState)
# ==============================================================================
juce_add_console_app(ApolloMpcSlice2ATests
    PRODUCT_NAME "ApolloMpcSlice2ATests"
)

target_sources(ApolloMpcSlice2ATests PRIVATE
    tests/MpcSlice2ATests.cpp
    Source/Audio/MpcPadSampler.cpp
    Source/Audio/MpcPadSampler.h
    Source/Audio/MpcSampleChopper.cpp
    Source/Audio/MpcSampleChopper.h
    Source/Audio/MpcNoteRepeatEngine.cpp
    Source/Audio/MpcNoteRepeatEngine.h
    Source/Audio/AkaiMpcController.cpp
    Source/Audio/AkaiMpcController.h
    Source/Audio/ExpansionInstrumentLoader.cpp
    Source/Audio/ExpansionInstrumentLoader.h
    Source/Project/ProjectState.cpp
    Source/Project/ProjectState.h
)

target_include_directories(ApolloMpcSlice2ATests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/Source
)

target_link_libraries(ApolloMpcSlice2ATests PRIVATE
    juce::juce_core
    juce::juce_data_structures
    juce::juce_events
    juce::juce_audio_basics
    juce::juce_audio_devices
    juce::juce_audio_formats
    PUBLIC
    juce::juce_recommended_config_flags
    juce::juce_recommended_warning_flags
)

target_compile_definitions(ApolloMpcSlice2ATests PRIVATE
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_DIRECT2D=0
)

if(WIN32)
    target_compile_definitions(ApolloMpcSlice2ATests PRIVATE _UNICODE UNICODE WIN32_LEAN_AND_MEAN)
    if(MSVC)
        target_compile_options(ApolloMpcSlice2ATests PRIVATE /utf-8)
    endif()
    target_link_libraries(ApolloMpcSlice2ATests PRIVATE winmm)
endif()

# ==============================================================================
# Headless C++ Unit Tests (Round 2 Part 2, Slice 2B: Sample Chop Editor DSP,
# Lazy Chop, Chop Preview Voice, Pad Mute LEDs, Master Resample, WASAPI Process Loopback)
# ==============================================================================
juce_add_console_app(ApolloMpcSlice2BTests
    PRODUCT_NAME "ApolloMpcSlice2BTests"
)

target_sources(ApolloMpcSlice2BTests PRIVATE
    tests/MpcSlice2BTests.cpp
    Source/Audio/AudioEngine.cpp
    Source/Audio/AudioEngine.h
    Source/Audio/ApolloAnalogSynth.cpp
    Source/Audio/ApolloAnalogSynth.h
    Source/Audio/HybridInstrument.cpp
    Source/Audio/HybridInstrument.h
    Source/Audio/HostedPluginInstrument.cpp
    Source/Audio/HostedPluginInstrument.h
    Source/Audio/PluginHostManager.cpp
    Source/Audio/PluginHostManager.h
    Source/Audio/InstrumentCatalog.cpp
    Source/Audio/InstrumentCatalog.h
    Source/Audio/AudioTrackEngine.cpp
    Source/Audio/AudioTrackEngine.h
    Source/Audio/StemLoudnessAnalyzer.h
    Source/Audio/IndependentAudioInput.cpp
    Source/Audio/IndependentAudioInput.h
    Source/Audio/MidiPlayer.cpp
    Source/Audio/MidiPlayer.h
    Source/Audio/SimpleSynthVoice.h
    Source/Audio/SamplerInstrument.cpp
    Source/Audio/SamplerInstrument.h
    Source/Audio/SF2Instrument.cpp
    Source/Audio/SF2Instrument.h
    Source/Audio/SFZParser.cpp
    Source/Audio/SFZParser.h
    Source/Audio/SFZInstrument.cpp
    Source/Audio/SFZInstrument.h
    Source/Audio/MixerGraph.cpp
    Source/Audio/MixerGraph.h
    Source/Audio/Processors/GainProcessor.cpp
    Source/Audio/Processors/PanProcessor.cpp
    Source/Audio/Processors/MSProcessor.cpp
    Source/Audio/Processors/TonalBalanceEQProcessor.cpp
    Source/Audio/MpcNoteRepeatEngine.cpp
    Source/Audio/MpcNoteRepeatEngine.h
    Source/Audio/MpcPadSampler.cpp
    Source/Audio/MpcPadSampler.h
    Source/Audio/MpcSampleChopper.cpp
    Source/Audio/MpcSampleChopper.h
    Source/Audio/MpcSampleCaptureEngine.cpp
    Source/Audio/MpcSampleCaptureEngine.h
    Source/Audio/AkaiMpcController.cpp
    Source/Audio/AkaiMpcController.h
    Source/Audio/WasapiLoopbackCapture.cpp
    Source/Audio/WasapiLoopbackCapture.h
    Source/Audio/ExpansionInstrumentLoader.cpp
    Source/Audio/ExpansionInstrumentLoader.h
    Source/Project/ProjectState.cpp
    Source/Project/ProjectState.h
    Source/Communication/PythonManager.cpp
    Source/Communication/PythonManager.h
    Source/UI/Browser/StudioBrowserComponent.cpp
    Source/UI/Browser/StudioBrowserComponent.h
    Source/UI/Visualization/MpcSampleChopComponent.cpp
    Source/UI/Visualization/MpcSampleChopComponent.h
)

target_include_directories(ApolloMpcSlice2BTests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/Source
)

target_link_libraries(ApolloMpcSlice2BTests PRIVATE
    juce::juce_core
    juce::juce_data_structures
    juce::juce_events
    juce::juce_audio_basics
    juce::juce_audio_devices
    juce::juce_audio_formats
    juce::juce_audio_processors
    juce::juce_audio_utils
    juce::juce_dsp
    juce::juce_graphics
    juce::juce_gui_basics
    PUBLIC
    juce::juce_recommended_config_flags
    juce::juce_recommended_warning_flags
)

target_compile_definitions(ApolloMpcSlice2BTests PRIVATE
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_DIRECT2D=0
    JUCE_PLUGINHOST_VST3=1
    JUCE_VST3_CAN_REPLACE_VST2=0
)

if(WIN32)
    target_compile_definitions(ApolloMpcSlice2BTests PRIVATE _UNICODE UNICODE WIN32_LEAN_AND_MEAN JUCE_ASIO=1)
    if(MSVC)
        target_compile_options(ApolloMpcSlice2BTests PRIVATE /utf-8)
    endif()
    target_link_libraries(ApolloMpcSlice2BTests PRIVATE winmm ole32)
endif()

# ==============================================================================
# Headless C++ Unit Tests (Audio Tracks Slice A: AudioTrackEngine DSP, Clip
# Scheduling & SRC, Multi-Track 24-Bit WAV Recording & Latency Compensation,
# Metronome Click, Full-Duplex AudioEngine, Unified Solo, & ProjectState .mmg)
# ==============================================================================
juce_add_console_app(ApolloAudioTrackTests
    PRODUCT_NAME "ApolloAudioTrackTests"
)

target_sources(ApolloAudioTrackTests PRIVATE
    tests/AudioTrackTests.cpp
    Source/Audio/AudioTrackEngine.cpp
    Source/Audio/AudioTrackEngine.h
    Source/Audio/StemLoudnessAnalyzer.h
    Source/Audio/IndependentAudioInput.cpp
    Source/Audio/IndependentAudioInput.h
    Source/Audio/AudioEngine.cpp
    Source/Audio/AudioEngine.h
    Source/Audio/ApolloAnalogSynth.cpp
    Source/Audio/ApolloAnalogSynth.h
    Source/Audio/HybridInstrument.cpp
    Source/Audio/HybridInstrument.h
    Source/Audio/HostedPluginInstrument.cpp
    Source/Audio/HostedPluginInstrument.h
    Source/Audio/PluginHostManager.cpp
    Source/Audio/PluginHostManager.h
    Source/Audio/InstrumentCatalog.cpp
    Source/Audio/InstrumentCatalog.h
    Source/Audio/MidiPlayer.cpp
    Source/Audio/MidiPlayer.h
    Source/Audio/SimpleSynthVoice.h
    Source/Audio/SamplerInstrument.cpp
    Source/Audio/SamplerInstrument.h
    Source/Audio/SF2Instrument.cpp
    Source/Audio/SF2Instrument.h
    Source/Audio/SFZParser.cpp
    Source/Audio/SFZParser.h
    Source/Audio/SFZInstrument.cpp
    Source/Audio/SFZInstrument.h
    Source/Audio/MixerGraph.cpp
    Source/Audio/MixerGraph.h
    Source/Audio/Processors/GainProcessor.cpp
    Source/Audio/Processors/PanProcessor.cpp
    Source/Audio/Processors/MSProcessor.cpp
    Source/Audio/Processors/ClipperProcessor.h
    Source/Audio/Processors/TransientShaperProcessor.h
    Source/Audio/Processors/MultibandProcessor.h
    Source/Audio/Processors/TonalBalanceEQProcessor.cpp
    Source/Audio/MpcNoteRepeatEngine.cpp
    Source/Audio/MpcNoteRepeatEngine.h
    Source/Audio/MpcPadSampler.cpp
    Source/Audio/MpcPadSampler.h
    Source/Audio/MpcSampleChopper.cpp
    Source/Audio/MpcSampleChopper.h
    Source/Audio/AkaiMpcController.cpp
    Source/Audio/AkaiMpcController.h
    Source/Audio/ExpansionInstrumentLoader.cpp
    Source/Audio/ExpansionInstrumentLoader.h
    Source/Project/ProjectState.cpp
    Source/Project/ProjectState.h
    Source/UI/ApolloSynthInspector.cpp
    Source/UI/ApolloSynthInspector.h
    Source/UI/GrandInstrumentDesignerComponent.cpp
    Source/UI/GrandInstrumentDesignerComponent.h
    Source/UI/AudioStemInspector.cpp
    Source/UI/AudioStemInspector.h
    Source/Application/AppState.cpp
    Source/Application/AppState.h
    Source/Application/AppConfig.h
)

target_include_directories(ApolloAudioTrackTests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/Source
)

target_link_libraries(ApolloAudioTrackTests PRIVATE
    juce::juce_core
    juce::juce_data_structures
    juce::juce_events
    juce::juce_audio_basics
    juce::juce_audio_devices
    juce::juce_audio_formats
    juce::juce_audio_processors
    juce::juce_audio_utils
    juce::juce_dsp
    juce::juce_graphics
    juce::juce_gui_basics
    PUBLIC
    juce::juce_recommended_config_flags
    juce::juce_recommended_warning_flags
)

target_compile_definitions(ApolloAudioTrackTests PRIVATE
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_DIRECT2D=0
    JUCE_PLUGINHOST_VST3=1
    JUCE_VST3_CAN_REPLACE_VST2=0
)

if(WIN32)
    target_compile_definitions(ApolloAudioTrackTests PRIVATE _UNICODE UNICODE WIN32_LEAN_AND_MEAN JUCE_ASIO=1)
    if(MSVC)
        target_compile_options(ApolloAudioTrackTests PRIVATE /utf-8)
    endif()
    target_link_libraries(ApolloAudioTrackTests PRIVATE winmm ole32)
endif()

# ==============================================================================
# Headless C++ Unit Tests (Producer Agent Slice 1: ACP/Types JSON, .mmg Thread
# Persistence, Live Streaming Cards, Tool Activity Pills, Ask/1-Click/Auto)
# ==============================================================================
juce_add_console_app(ApolloAgentSlice1Tests
    PRODUCT_NAME "ApolloAgentSlice1Tests"
)

target_sources(ApolloAgentSlice1Tests PRIVATE
    tests/AgentSlice1Tests.cpp
    Source/Application/AppState.cpp
    Source/Application/AppState.h
    Source/Application/AppConfig.h
    Source/Application/SponsorFeedTypes.h
    Source/Project/ProjectState.cpp
    Source/Project/ProjectState.h
    Source/Project/AgentThreadState.cpp
    Source/Project/AgentThreadState.h
    Source/Project/DawToolExecutor.cpp
    Source/Project/DawToolExecutor.h
    Source/Audio/AudioEngine.cpp
    Source/Audio/AudioEngine.h
    Source/Audio/ApolloAnalogSynth.cpp
    Source/Audio/ApolloAnalogSynth.h
    Source/Audio/HybridInstrument.cpp
    Source/Audio/HybridInstrument.h
    Source/Audio/HostedPluginInstrument.cpp
    Source/Audio/HostedPluginInstrument.h
    Source/Audio/PluginHostManager.cpp
    Source/Audio/PluginHostManager.h
    Source/Audio/InstrumentCatalog.cpp
    Source/Audio/InstrumentCatalog.h
    Source/Audio/AudioTrackEngine.cpp
    Source/Audio/AudioTrackEngine.h
    Source/Audio/StemLoudnessAnalyzer.h
    Source/Audio/IndependentAudioInput.cpp
    Source/Audio/IndependentAudioInput.h
    Source/Audio/MidiPlayer.cpp
    Source/Audio/MidiPlayer.h
    Source/Audio/SimpleSynthVoice.h
    Source/Audio/SamplerInstrument.cpp
    Source/Audio/SamplerInstrument.h
    Source/Audio/SF2Instrument.cpp
    Source/Audio/SF2Instrument.h
    Source/Audio/SFZParser.cpp
    Source/Audio/SFZParser.h
    Source/Audio/SFZInstrument.cpp
    Source/Audio/SFZInstrument.h
    Source/Audio/MixerGraph.cpp
    Source/Audio/MixerGraph.h
    Source/Audio/Processors/GainProcessor.cpp
    Source/Audio/Processors/PanProcessor.cpp
    Source/Audio/Processors/MSProcessor.cpp
    Source/Audio/Processors/ClipperProcessor.h
    Source/Audio/Processors/TransientShaperProcessor.h
    Source/Audio/Processors/MultibandProcessor.h
    Source/Audio/Processors/TonalBalanceEQProcessor.cpp
    Source/Audio/TonalBalanceAnalyzer.cpp
    Source/Audio/TonalBalanceAnalyzer.h
    Source/Audio/WasapiLoopbackCapture.cpp
    Source/Audio/WasapiLoopbackCapture.h
    Source/Audio/MpcNoteRepeatEngine.cpp
    Source/Audio/MpcNoteRepeatEngine.h
    Source/Audio/MpcPadSampler.cpp
    Source/Audio/MpcPadSampler.h
    Source/Audio/MpcSampleChopper.cpp
    Source/Audio/MpcSampleChopper.h
    Source/Audio/MpcSampleCaptureEngine.cpp
    Source/Audio/MpcSampleCaptureEngine.h
    Source/Audio/AkaiMpcController.cpp
    Source/Audio/AkaiMpcController.h
    Source/Audio/ExpansionInstrumentLoader.cpp
    Source/Audio/ExpansionInstrumentLoader.h
    Source/Communication/AgentBridgeClient.cpp
    Source/Communication/AgentBridgeClient.h
    Source/Communication/Messages.h
    Source/Communication/OSCBridge.cpp
    Source/Communication/OSCBridge.h
    Source/Communication/PythonManager.cpp
    Source/Communication/PythonManager.h
    Source/UI/Agent/AgentTypes.h
    Source/UI/Agent/AgentSettingsDialog.cpp
    Source/UI/Agent/AgentSettingsDialog.h
    Source/UI/Browser/StudioBrowserComponent.cpp
    Source/UI/Browser/StudioBrowserComponent.h
    Source/UI/ProgressOverlay.cpp
    Source/UI/ProgressOverlay.h
    Source/UI/ExpansionBrowserPanel.cpp
    Source/UI/ExpansionBrowserPanel.h
    Source/UI/GenreSelector.cpp
    Source/UI/GenreSelector.h
    Source/UI/PromptHistoryManager.cpp
    Source/UI/PromptHistoryManager.h
    Source/UI/PromptPanel.cpp
    Source/UI/PromptPanel.h
    Source/UI/TransportComponent.cpp
    Source/UI/TransportComponent.h
    Source/UI/AudioSettingsDialog.cpp
    Source/UI/AudioSettingsDialog.h
    Source/UI/TimelineComponent.cpp
    Source/UI/TimelineComponent.h
    Source/UI/FloatingToolWindow.cpp
    Source/UI/FloatingToolWindow.h
    Source/UI/RecentFilesPanel.cpp
    Source/UI/RecentFilesPanel.h
    Source/UI/TakeLaneComponent.cpp
    Source/UI/TakeLaneComponent.h
    Source/UI/VisualizationPanel.cpp
    Source/UI/VisualizationPanel.h
    Source/UI/ApolloSynthInspector.cpp
    Source/UI/ApolloSynthInspector.h
    Source/UI/GrandInstrumentDesignerComponent.cpp
    Source/UI/GrandInstrumentDesignerComponent.h
    Source/UI/AudioStemInspector.cpp
    Source/UI/AudioStemInspector.h
    Source/UI/TrackDeviceStrip.cpp
    Source/UI/TrackDeviceStrip.h
    Source/UI/TrackList/TrackHeaderComponent.cpp
    Source/UI/TrackList/TrackHeaderComponent.h
    Source/UI/TrackList/ArrangementView.cpp
    Source/UI/TrackList/ArrangementView.h
    Source/UI/Visualization/PianoRollComponent.cpp
    Source/UI/Visualization/PianoRollComponent.h
    Source/UI/Visualization/MpcPadDeckComponent.cpp
    Source/UI/Visualization/MpcPadDeckComponent.h
    Source/UI/Visualization/MpcSampleChopComponent.cpp
    Source/UI/Visualization/MpcSampleChopComponent.h
    Source/UI/Visualization/WaveformComponent.cpp
    Source/UI/Visualization/WaveformComponent.h
    Source/UI/Visualization/SpectrumComponent.cpp
    Source/UI/Visualization/SpectrumComponent.h
    Source/UI/Visualization/GenreTheme.h
)

target_include_directories(ApolloAgentSlice1Tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/Source
)

target_link_libraries(ApolloAgentSlice1Tests PRIVATE
    juce::juce_core
    juce::juce_data_structures
    juce::juce_events
    juce::juce_audio_basics
    juce::juce_audio_devices
    juce::juce_audio_formats
    juce::juce_audio_processors
    juce::juce_audio_utils
    juce::juce_dsp
    juce::juce_graphics
    juce::juce_gui_basics
    juce::juce_gui_extra
    juce::juce_osc
    PUBLIC
    juce::juce_recommended_config_flags
    juce::juce_recommended_warning_flags
)

target_compile_definitions(ApolloAgentSlice1Tests PRIVATE
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_DIRECT2D=0
    JUCE_USE_OSC=1
    JUCE_PLUGINHOST_VST3=1
    JUCE_VST3_CAN_REPLACE_VST2=0
)

if(WIN32)
    target_compile_definitions(ApolloAgentSlice1Tests PRIVATE _UNICODE UNICODE WIN32_LEAN_AND_MEAN JUCE_ASIO=1)
    if(MSVC)
        target_compile_options(ApolloAgentSlice1Tests PRIVATE /utf-8)
    endif()
    target_link_libraries(ApolloAgentSlice1Tests PRIVATE ws2_32 winmm ole32)
endif()

# ==============================================================================
# Headless C++ E2E Tests (Slice 10C: Project Lifecycle .mmg Save/Switch/Reload,
# Single-Shot Clobber Guard, SFZ SRC/Headroom, SF2 Lock-Free FIFO & Chord
# Portamento, GM Drum Channel 9 Guard, Lookahead Limiter & Ethiopian Remap)
# ==============================================================================
juce_add_console_app(ApolloLifecycleAndLiveMixTests
    PRODUCT_NAME "ApolloLifecycleAndLiveMixTests"
)

target_sources(ApolloLifecycleAndLiveMixTests PRIVATE
    tests/ProjectLifecycleAndLiveMixTests.cpp
    Source/Audio/AudioTrackEngine.cpp
    Source/Audio/AudioTrackEngine.h
    Source/Audio/StemLoudnessAnalyzer.h
    Source/Audio/IndependentAudioInput.cpp
    Source/Audio/IndependentAudioInput.h
    Source/Audio/AudioEngine.cpp
    Source/Audio/AudioEngine.h
    Source/Audio/ApolloAnalogSynth.cpp
    Source/Audio/ApolloAnalogSynth.h
    Source/Audio/HybridInstrument.cpp
    Source/Audio/HybridInstrument.h
    Source/Audio/HostedPluginInstrument.cpp
    Source/Audio/HostedPluginInstrument.h
    Source/Audio/PluginHostManager.cpp
    Source/Audio/PluginHostManager.h
    Source/Audio/InstrumentCatalog.cpp
    Source/Audio/InstrumentCatalog.h
    Source/Audio/MidiPlayer.cpp
    Source/Audio/MidiPlayer.h
    Source/Audio/SimpleSynthVoice.h
    Source/Audio/SamplerInstrument.cpp
    Source/Audio/SamplerInstrument.h
    Source/Audio/SF2Instrument.cpp
    Source/Audio/SF2Instrument.h
    Source/Audio/SFZParser.cpp
    Source/Audio/SFZParser.h
    Source/Audio/SFZInstrument.cpp
    Source/Audio/SFZInstrument.h
    Source/Audio/MixerGraph.cpp
    Source/Audio/MixerGraph.h
    Source/Audio/Processors/GainProcessor.cpp
    Source/Audio/Processors/PanProcessor.cpp
    Source/Audio/Processors/MSProcessor.cpp
    Source/Audio/Processors/ClipperProcessor.h
    Source/Audio/Processors/TransientShaperProcessor.h
    Source/Audio/Processors/MultibandProcessor.h
    Source/Audio/Processors/TonalBalanceEQProcessor.cpp
    Source/Audio/MpcNoteRepeatEngine.cpp
    Source/Audio/MpcNoteRepeatEngine.h
    Source/Audio/MpcPadSampler.cpp
    Source/Audio/MpcPadSampler.h
    Source/Audio/MpcSampleChopper.cpp
    Source/Audio/MpcSampleChopper.h
    Source/Audio/AkaiMpcController.cpp
    Source/Audio/AkaiMpcController.h
    Source/Audio/ExpansionInstrumentLoader.cpp
    Source/Audio/ExpansionInstrumentLoader.h
    Source/Project/ProjectState.cpp
    Source/Project/ProjectState.h
    Source/UI/ApolloSynthInspector.cpp
    Source/UI/ApolloSynthInspector.h
    Source/UI/GrandInstrumentDesignerComponent.cpp
    Source/UI/GrandInstrumentDesignerComponent.h
    Source/UI/AudioStemInspector.cpp
    Source/UI/AudioStemInspector.h
    Source/UI/TrackList/TrackHeaderComponent.cpp
    Source/UI/TrackList/TrackHeaderComponent.h
    Source/Application/AppState.cpp
    Source/Application/AppState.h
    Source/Application/AppConfig.h
)

target_include_directories(ApolloLifecycleAndLiveMixTests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/Source
)

target_link_libraries(ApolloLifecycleAndLiveMixTests PRIVATE
    juce::juce_core
    juce::juce_data_structures
    juce::juce_events
    juce::juce_audio_basics
    juce::juce_audio_devices
    juce::juce_audio_formats
    juce::juce_audio_processors
    juce::juce_audio_utils
    juce::juce_dsp
    juce::juce_graphics
    juce::juce_gui_basics
    juce::juce_gui_extra
    juce::juce_osc
    PUBLIC
    juce::juce_recommended_config_flags
    juce::juce_recommended_warning_flags
)

target_compile_definitions(ApolloLifecycleAndLiveMixTests PRIVATE
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_DIRECT2D=0
    JUCE_USE_OSC=1
    JUCE_PLUGINHOST_VST3=1
    JUCE_VST3_CAN_REPLACE_VST2=0
)

if(WIN32)
    target_compile_definitions(ApolloLifecycleAndLiveMixTests PRIVATE _UNICODE UNICODE WIN32_LEAN_AND_MEAN JUCE_ASIO=1)
    if(MSVC)
        target_compile_options(ApolloLifecycleAndLiveMixTests PRIVATE /utf-8)
    endif()
    target_link_libraries(ApolloLifecycleAndLiveMixTests PRIVATE ws2_32 winmm ole32)
endif()

# ==============================================================================
# Headless C++ E2E Tests (Slice 17B: Zero-Copy Stem / Vocal / Loop -> 16 MPC Pads,
# Precision Loop Zero-Pop, Atomic 1-Step Undo/Redo, Files Entry & Chop Handoff)
# ==============================================================================
juce_add_console_app(ApolloStemChop16PadsTests
    PRODUCT_NAME "ApolloStemChop16PadsTests"
)

target_sources(ApolloStemChop16PadsTests PRIVATE
    tests/StemChopTo16PadsTests.cpp
    Source/Application/AppState.cpp
    Source/Application/AppState.h
    Source/Application/AppConfig.h
    Source/Project/ProjectState.cpp
    Source/Project/ProjectState.h
    Source/Project/AgentThreadState.cpp
    Source/Project/AgentThreadState.h
    Source/Project/DawToolExecutor.cpp
    Source/Project/DawToolExecutor.h
    Source/Audio/AudioEngine.cpp
    Source/Audio/AudioEngine.h
    Source/Audio/ApolloAnalogSynth.cpp
    Source/Audio/ApolloAnalogSynth.h
    Source/Audio/HybridInstrument.cpp
    Source/Audio/HybridInstrument.h
    Source/Audio/HostedPluginInstrument.cpp
    Source/Audio/HostedPluginInstrument.h
    Source/Audio/PluginHostManager.cpp
    Source/Audio/PluginHostManager.h
    Source/Audio/InstrumentCatalog.cpp
    Source/Audio/InstrumentCatalog.h
    Source/Audio/AudioTrackEngine.cpp
    Source/Audio/AudioTrackEngine.h
    Source/Audio/StemLoudnessAnalyzer.h
    Source/Audio/IndependentAudioInput.cpp
    Source/Audio/IndependentAudioInput.h
    Source/Audio/MidiPlayer.cpp
    Source/Audio/MidiPlayer.h
    Source/Audio/SimpleSynthVoice.h
    Source/Audio/SamplerInstrument.cpp
    Source/Audio/SamplerInstrument.h
    Source/Audio/SF2Instrument.cpp
    Source/Audio/SF2Instrument.h
    Source/Audio/SFZParser.cpp
    Source/Audio/SFZParser.h
    Source/Audio/SFZInstrument.cpp
    Source/Audio/SFZInstrument.h
    Source/Audio/MixerGraph.cpp
    Source/Audio/MixerGraph.h
    Source/Audio/Processors/GainProcessor.cpp
    Source/Audio/Processors/PanProcessor.cpp
    Source/Audio/Processors/MSProcessor.cpp
    Source/Audio/Processors/ClipperProcessor.h
    Source/Audio/Processors/TransientShaperProcessor.h
    Source/Audio/Processors/MultibandProcessor.h
    Source/Audio/Processors/TonalBalanceEQProcessor.cpp
    Source/Audio/TonalBalanceAnalyzer.cpp
    Source/Audio/TonalBalanceAnalyzer.h
    Source/Audio/WasapiLoopbackCapture.cpp
    Source/Audio/WasapiLoopbackCapture.h
    Source/Audio/MpcNoteRepeatEngine.cpp
    Source/Audio/MpcNoteRepeatEngine.h
    Source/Audio/MpcPadSampler.cpp
    Source/Audio/MpcPadSampler.h
    Source/Audio/MpcSampleChopper.cpp
    Source/Audio/MpcSampleChopper.h
    Source/Audio/MpcSampleCaptureEngine.cpp
    Source/Audio/MpcSampleCaptureEngine.h
    Source/Audio/AkaiMpcController.cpp
    Source/Audio/AkaiMpcController.h
    Source/Audio/ExpansionInstrumentLoader.cpp
    Source/Audio/ExpansionInstrumentLoader.h
    Source/Communication/AgentBridgeClient.cpp
    Source/Communication/AgentBridgeClient.h
    Source/Communication/Messages.h
    Source/Communication/OSCBridge.cpp
    Source/Communication/OSCBridge.h
    Source/Communication/PythonManager.cpp
    Source/Communication/PythonManager.h
    Source/UI/Agent/AgentTypes.h
    Source/UI/Agent/AgentSettingsDialog.cpp
    Source/UI/Agent/AgentSettingsDialog.h
    Source/UI/Browser/StudioBrowserComponent.cpp
    Source/UI/Browser/StudioBrowserComponent.h
    Source/UI/ExpansionBrowserPanel.cpp
    Source/UI/ExpansionBrowserPanel.h
    Source/UI/GenreSelector.cpp
    Source/UI/GenreSelector.h
    Source/UI/PromptHistoryManager.cpp
    Source/UI/PromptHistoryManager.h
    Source/UI/PromptPanel.cpp
    Source/UI/PromptPanel.h
    Source/UI/TransportComponent.cpp
    Source/UI/TransportComponent.h
    Source/UI/AudioSettingsDialog.cpp
    Source/UI/AudioSettingsDialog.h
    Source/UI/TimelineComponent.cpp
    Source/UI/TimelineComponent.h
    Source/UI/FloatingToolWindow.cpp
    Source/UI/FloatingToolWindow.h
    Source/UI/RecentFilesPanel.cpp
    Source/UI/RecentFilesPanel.h
    Source/UI/TakeLaneComponent.cpp
    Source/UI/TakeLaneComponent.h
    Source/UI/VisualizationPanel.cpp
    Source/UI/VisualizationPanel.h
    Source/UI/ApolloSynthInspector.cpp
    Source/UI/ApolloSynthInspector.h
    Source/UI/GrandInstrumentDesignerComponent.cpp
    Source/UI/GrandInstrumentDesignerComponent.h
    Source/UI/AudioStemInspector.cpp
    Source/UI/AudioStemInspector.h
    Source/UI/TrackDeviceStrip.cpp
    Source/UI/TrackDeviceStrip.h
    Source/UI/FXChainPanel.cpp
    Source/UI/FXChainPanel.h
    Source/UI/TrackList/TrackHeaderComponent.cpp
    Source/UI/TrackList/TrackHeaderComponent.h
    Source/UI/TrackList/ArrangementView.cpp
    Source/UI/TrackList/ArrangementView.h
    Source/UI/Visualization/PianoRollComponent.cpp
    Source/UI/Visualization/PianoRollComponent.h
    Source/UI/Visualization/MpcPadDeckComponent.cpp
    Source/UI/Visualization/MpcPadDeckComponent.h
    Source/UI/Visualization/MpcSampleChopComponent.cpp
    Source/UI/Visualization/MpcSampleChopComponent.h
    Source/UI/Visualization/WaveformComponent.cpp
    Source/UI/Visualization/WaveformComponent.h
    Source/UI/Visualization/SpectrumComponent.cpp
    Source/UI/Visualization/SpectrumComponent.h
    Source/UI/Visualization/GenreTheme.h
)

target_include_directories(ApolloStemChop16PadsTests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/Source
)

target_link_libraries(ApolloStemChop16PadsTests PRIVATE
    juce::juce_core
    juce::juce_data_structures
    juce::juce_events
    juce::juce_audio_basics
    juce::juce_audio_devices
    juce::juce_audio_formats
    juce::juce_audio_processors
    juce::juce_audio_utils
    juce::juce_dsp
    juce::juce_graphics
    juce::juce_gui_basics
    juce::juce_gui_extra
    juce::juce_osc
    PUBLIC
    juce::juce_recommended_config_flags
    juce::juce_recommended_warning_flags
)

target_compile_definitions(ApolloStemChop16PadsTests PRIVATE
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_DIRECT2D=0
    JUCE_USE_OSC=1
    JUCE_PLUGINHOST_VST3=1
    JUCE_VST3_CAN_REPLACE_VST2=0
)

if(WIN32)
    target_compile_definitions(ApolloStemChop16PadsTests PRIVATE _UNICODE UNICODE WIN32_LEAN_AND_MEAN JUCE_ASIO=1)
    if(MSVC)
        target_compile_options(ApolloStemChop16PadsTests PRIVATE /utf-8)
    endif()
    target_link_libraries(ApolloStemChop16PadsTests PRIVATE ws2_32 winmm ole32)
endif()

# ==============================================================================
# Headless C++ E2E Tests (Slice 18B: Per-Track Independent 16-Pad Kits,
# Saved Sample Kits Dropdown, Arranger R/OVR <-> Pad Deck Sync, Transport Rec)
# ==============================================================================
juce_add_console_app(ApolloPerTrackKitsRecTests
    PRODUCT_NAME "ApolloPerTrackKitsRecTests"
)

target_sources(ApolloPerTrackKitsRecTests PRIVATE
    tests/PerTrackPadKitsAndRecordTests.cpp
    Source/Application/AppState.cpp
    Source/Application/AppState.h
    Source/Application/AppConfig.h
    Source/Project/ProjectState.cpp
    Source/Project/ProjectState.h
    Source/Project/AgentThreadState.cpp
    Source/Project/AgentThreadState.h
    Source/Project/DawToolExecutor.cpp
    Source/Project/DawToolExecutor.h
    Source/Audio/AudioEngine.cpp
    Source/Audio/AudioEngine.h
    Source/Audio/ApolloAnalogSynth.cpp
    Source/Audio/ApolloAnalogSynth.h
    Source/Audio/HybridInstrument.cpp
    Source/Audio/HybridInstrument.h
    Source/Audio/HostedPluginInstrument.cpp
    Source/Audio/HostedPluginInstrument.h
    Source/Audio/PluginHostManager.cpp
    Source/Audio/PluginHostManager.h
    Source/Audio/InstrumentCatalog.cpp
    Source/Audio/InstrumentCatalog.h
    Source/Audio/AudioTrackEngine.cpp
    Source/Audio/AudioTrackEngine.h
    Source/Audio/StemLoudnessAnalyzer.h
    Source/Audio/IndependentAudioInput.cpp
    Source/Audio/IndependentAudioInput.h
    Source/Audio/MidiPlayer.cpp
    Source/Audio/MidiPlayer.h
    Source/Audio/SimpleSynthVoice.h
    Source/Audio/SamplerInstrument.cpp
    Source/Audio/SamplerInstrument.h
    Source/Audio/SF2Instrument.cpp
    Source/Audio/SF2Instrument.h
    Source/Audio/SFZParser.cpp
    Source/Audio/SFZParser.h
    Source/Audio/SFZInstrument.cpp
    Source/Audio/SFZInstrument.h
    Source/Audio/MixerGraph.cpp
    Source/Audio/MixerGraph.h
    Source/Audio/Processors/GainProcessor.cpp
    Source/Audio/Processors/PanProcessor.cpp
    Source/Audio/Processors/MSProcessor.cpp
    Source/Audio/Processors/ClipperProcessor.h
    Source/Audio/Processors/TransientShaperProcessor.h
    Source/Audio/Processors/MultibandProcessor.h
    Source/Audio/Processors/TonalBalanceEQProcessor.cpp
    Source/Audio/TonalBalanceAnalyzer.cpp
    Source/Audio/TonalBalanceAnalyzer.h
    Source/Audio/WasapiLoopbackCapture.cpp
    Source/Audio/WasapiLoopbackCapture.h
    Source/Audio/MpcNoteRepeatEngine.cpp
    Source/Audio/MpcNoteRepeatEngine.h
    Source/Audio/MpcPadSampler.cpp
    Source/Audio/MpcPadSampler.h
    Source/Audio/MpcSampleChopper.cpp
    Source/Audio/MpcSampleChopper.h
    Source/Audio/MpcSampleCaptureEngine.cpp
    Source/Audio/MpcSampleCaptureEngine.h
    Source/Audio/AkaiMpcController.cpp
    Source/Audio/AkaiMpcController.h
    Source/Audio/ExpansionInstrumentLoader.cpp
    Source/Audio/ExpansionInstrumentLoader.h
    Source/Communication/AgentBridgeClient.cpp
    Source/Communication/AgentBridgeClient.h
    Source/Communication/Messages.h
    Source/Communication/OSCBridge.cpp
    Source/Communication/OSCBridge.h
    Source/Communication/PythonManager.cpp
    Source/Communication/PythonManager.h
    Source/UI/Agent/AgentTypes.h
    Source/UI/Agent/AgentSettingsDialog.cpp
    Source/UI/Agent/AgentSettingsDialog.h
    Source/UI/Browser/StudioBrowserComponent.cpp
    Source/UI/Browser/StudioBrowserComponent.h
    Source/UI/ExpansionBrowserPanel.cpp
    Source/UI/ExpansionBrowserPanel.h
    Source/UI/GenreSelector.cpp
    Source/UI/GenreSelector.h
    Source/UI/PromptHistoryManager.cpp
    Source/UI/PromptHistoryManager.h
    Source/UI/PromptPanel.cpp
    Source/UI/PromptPanel.h
    Source/UI/TransportComponent.cpp
    Source/UI/TransportComponent.h
    Source/UI/AudioSettingsDialog.cpp
    Source/UI/AudioSettingsDialog.h
    Source/UI/TimelineComponent.cpp
    Source/UI/TimelineComponent.h
    Source/UI/FloatingToolWindow.cpp
    Source/UI/FloatingToolWindow.h
    Source/UI/RecentFilesPanel.cpp
    Source/UI/RecentFilesPanel.h
    Source/UI/TakeLaneComponent.cpp
    Source/UI/TakeLaneComponent.h
    Source/UI/VisualizationPanel.cpp
    Source/UI/VisualizationPanel.h
    Source/UI/ApolloSynthInspector.cpp
    Source/UI/ApolloSynthInspector.h
    Source/UI/GrandInstrumentDesignerComponent.cpp
    Source/UI/GrandInstrumentDesignerComponent.h
    Source/UI/AudioStemInspector.cpp
    Source/UI/AudioStemInspector.h
    Source/UI/TrackDeviceStrip.cpp
    Source/UI/TrackDeviceStrip.h
    Source/UI/FXChainPanel.cpp
    Source/UI/FXChainPanel.h
    Source/UI/TrackList/TrackHeaderComponent.cpp
    Source/UI/TrackList/TrackHeaderComponent.h
    Source/UI/TrackList/ArrangementView.cpp
    Source/UI/TrackList/ArrangementView.h
    Source/UI/Visualization/PianoRollComponent.cpp
    Source/UI/Visualization/PianoRollComponent.h
    Source/UI/Visualization/MpcPadDeckComponent.cpp
    Source/UI/Visualization/MpcPadDeckComponent.h
    Source/UI/Visualization/MpcSampleChopComponent.cpp
    Source/UI/Visualization/MpcSampleChopComponent.h
    Source/UI/Visualization/WaveformComponent.cpp
    Source/UI/Visualization/WaveformComponent.h
    Source/UI/Visualization/SpectrumComponent.cpp
    Source/UI/Visualization/SpectrumComponent.h
    Source/UI/Visualization/GenreTheme.h
)

target_include_directories(ApolloPerTrackKitsRecTests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/Source
)

target_link_libraries(ApolloPerTrackKitsRecTests PRIVATE
    juce::juce_core
    juce::juce_data_structures
    juce::juce_events
    juce::juce_audio_basics
    juce::juce_audio_devices
    juce::juce_audio_formats
    juce::juce_audio_processors
    juce::juce_audio_utils
    juce::juce_dsp
    juce::juce_graphics
    juce::juce_gui_basics
    juce::juce_gui_extra
    juce::juce_osc
    PUBLIC
    juce::juce_recommended_config_flags
    juce::juce_recommended_warning_flags
)

target_compile_definitions(ApolloPerTrackKitsRecTests PRIVATE
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_DIRECT2D=0
    JUCE_USE_OSC=1
    JUCE_PLUGINHOST_VST3=1
    JUCE_VST3_CAN_REPLACE_VST2=0
)

if(WIN32)
    target_compile_definitions(ApolloPerTrackKitsRecTests PRIVATE _UNICODE UNICODE WIN32_LEAN_AND_MEAN JUCE_ASIO=1)
    if(MSVC)
        target_compile_options(ApolloPerTrackKitsRecTests PRIVATE /utf-8)
    endif()
    target_link_libraries(ApolloPerTrackKitsRecTests PRIVATE ws2_32 winmm ole32)
endif()

# ==============================================================================
# Headless C++ E2E Tests (Slice 18A: Piano Roll UX, Sustained Live Keys,
# Enlarged 2-Line MPC A01..A16 Key Labels, ScrollBars, Fit/Follow, Wheel Pan)
# ==============================================================================
juce_add_console_app(ApolloPianoRollUxTests
    PRODUCT_NAME "ApolloPianoRollUxTests"
)

target_sources(ApolloPianoRollUxTests PRIVATE
    tests/PianoRollUxSlice18ATests.cpp
    Source/Application/AppState.cpp
    Source/Application/AppState.h
    Source/Application/AppConfig.h
    Source/Project/ProjectState.cpp
    Source/Project/ProjectState.h
    Source/Project/AgentThreadState.cpp
    Source/Project/AgentThreadState.h
    Source/Project/DawToolExecutor.cpp
    Source/Project/DawToolExecutor.h
    Source/Audio/AudioEngine.cpp
    Source/Audio/AudioEngine.h
    Source/Audio/ApolloAnalogSynth.cpp
    Source/Audio/ApolloAnalogSynth.h
    Source/Audio/HybridInstrument.cpp
    Source/Audio/HybridInstrument.h
    Source/Audio/HostedPluginInstrument.cpp
    Source/Audio/HostedPluginInstrument.h
    Source/Audio/PluginHostManager.cpp
    Source/Audio/PluginHostManager.h
    Source/Audio/InstrumentCatalog.cpp
    Source/Audio/InstrumentCatalog.h
    Source/Audio/AudioTrackEngine.cpp
    Source/Audio/AudioTrackEngine.h
    Source/Audio/StemLoudnessAnalyzer.h
    Source/Audio/IndependentAudioInput.cpp
    Source/Audio/IndependentAudioInput.h
    Source/Audio/MidiPlayer.cpp
    Source/Audio/MidiPlayer.h
    Source/Audio/SimpleSynthVoice.h
    Source/Audio/SamplerInstrument.cpp
    Source/Audio/SamplerInstrument.h
    Source/Audio/SF2Instrument.cpp
    Source/Audio/SF2Instrument.h
    Source/Audio/SFZParser.cpp
    Source/Audio/SFZParser.h
    Source/Audio/SFZInstrument.cpp
    Source/Audio/SFZInstrument.h
    Source/Audio/MixerGraph.cpp
    Source/Audio/MixerGraph.h
    Source/Audio/Processors/GainProcessor.cpp
    Source/Audio/Processors/PanProcessor.cpp
    Source/Audio/Processors/MSProcessor.cpp
    Source/Audio/Processors/ClipperProcessor.h
    Source/Audio/Processors/TransientShaperProcessor.h
    Source/Audio/Processors/MultibandProcessor.h
    Source/Audio/Processors/TonalBalanceEQProcessor.cpp
    Source/Audio/TonalBalanceAnalyzer.cpp
    Source/Audio/TonalBalanceAnalyzer.h
    Source/Audio/WasapiLoopbackCapture.cpp
    Source/Audio/WasapiLoopbackCapture.h
    Source/Audio/MpcNoteRepeatEngine.cpp
    Source/Audio/MpcNoteRepeatEngine.h
    Source/Audio/MpcPadSampler.cpp
    Source/Audio/MpcPadSampler.h
    Source/Audio/MpcSampleChopper.cpp
    Source/Audio/MpcSampleChopper.h
    Source/Audio/MpcSampleCaptureEngine.cpp
    Source/Audio/MpcSampleCaptureEngine.h
    Source/Audio/AkaiMpcController.cpp
    Source/Audio/AkaiMpcController.h
    Source/Audio/ExpansionInstrumentLoader.cpp
    Source/Audio/ExpansionInstrumentLoader.h
    Source/Communication/AgentBridgeClient.cpp
    Source/Communication/AgentBridgeClient.h
    Source/Communication/Messages.h
    Source/Communication/OSCBridge.cpp
    Source/Communication/OSCBridge.h
    Source/Communication/PythonManager.cpp
    Source/Communication/PythonManager.h
    Source/UI/Agent/AgentTypes.h
    Source/UI/Agent/AgentSettingsDialog.cpp
    Source/UI/Agent/AgentSettingsDialog.h
    Source/UI/Browser/StudioBrowserComponent.cpp
    Source/UI/Browser/StudioBrowserComponent.h
    Source/UI/ExpansionBrowserPanel.cpp
    Source/UI/ExpansionBrowserPanel.h
    Source/UI/GenreSelector.cpp
    Source/UI/GenreSelector.h
    Source/UI/PromptHistoryManager.cpp
    Source/UI/PromptHistoryManager.h
    Source/UI/PromptPanel.cpp
    Source/UI/PromptPanel.h
    Source/UI/TransportComponent.cpp
    Source/UI/TransportComponent.h
    Source/UI/AudioSettingsDialog.cpp
    Source/UI/AudioSettingsDialog.h
    Source/UI/TimelineComponent.cpp
    Source/UI/TimelineComponent.h
    Source/UI/FloatingToolWindow.cpp
    Source/UI/FloatingToolWindow.h
    Source/UI/RecentFilesPanel.cpp
    Source/UI/RecentFilesPanel.h
    Source/UI/TakeLaneComponent.cpp
    Source/UI/TakeLaneComponent.h
    Source/UI/VisualizationPanel.cpp
    Source/UI/VisualizationPanel.h
    Source/UI/ApolloSynthInspector.cpp
    Source/UI/ApolloSynthInspector.h
    Source/UI/GrandInstrumentDesignerComponent.cpp
    Source/UI/GrandInstrumentDesignerComponent.h
    Source/UI/AudioStemInspector.cpp
    Source/UI/AudioStemInspector.h
    Source/UI/TrackDeviceStrip.cpp
    Source/UI/TrackDeviceStrip.h
    Source/UI/FXChainPanel.cpp
    Source/UI/FXChainPanel.h
    Source/UI/TrackList/TrackHeaderComponent.cpp
    Source/UI/TrackList/TrackHeaderComponent.h
    Source/UI/TrackList/ArrangementView.cpp
    Source/UI/TrackList/ArrangementView.h
    Source/UI/Visualization/PianoRollComponent.cpp
    Source/UI/Visualization/PianoRollComponent.h
    Source/UI/Visualization/MpcPadDeckComponent.cpp
    Source/UI/Visualization/MpcPadDeckComponent.h
    Source/UI/Visualization/MpcSampleChopComponent.cpp
    Source/UI/Visualization/MpcSampleChopComponent.h
    Source/UI/Visualization/WaveformComponent.cpp
    Source/UI/Visualization/WaveformComponent.h
    Source/UI/Visualization/SpectrumComponent.cpp
    Source/UI/Visualization/SpectrumComponent.h
    Source/UI/Visualization/GenreTheme.h
)

target_include_directories(ApolloPianoRollUxTests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/Source
)

target_link_libraries(ApolloPianoRollUxTests PRIVATE
    juce::juce_core
    juce::juce_data_structures
    juce::juce_events
    juce::juce_audio_basics
    juce::juce_audio_devices
    juce::juce_audio_formats
    juce::juce_audio_processors
    juce::juce_audio_utils
    juce::juce_dsp
    juce::juce_graphics
    juce::juce_gui_basics
    juce::juce_gui_extra
    juce::juce_osc
    PUBLIC
    juce::juce_recommended_config_flags
    juce::juce_recommended_warning_flags
)

target_compile_definitions(ApolloPianoRollUxTests PRIVATE
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_DIRECT2D=0
    JUCE_USE_OSC=1
    JUCE_PLUGINHOST_VST3=1
    JUCE_VST3_CAN_REPLACE_VST2=0
)

if(WIN32)
    target_compile_definitions(ApolloPianoRollUxTests PRIVATE _UNICODE UNICODE WIN32_LEAN_AND_MEAN JUCE_ASIO=1)
    if(MSVC)
        target_compile_options(ApolloPianoRollUxTests PRIVATE /utf-8)
    endif()
    target_link_libraries(ApolloPianoRollUxTests PRIVATE ws2_32 winmm ole32)
endif()

# ==============================================================================
# Headless C++ E2E Tests (Slice 19B: MIDI Clip Regions in Arrange - G19B-01..06)
# ==============================================================================
juce_add_console_app(ApolloMidiClipRegionsTests
    PRODUCT_NAME "ApolloMidiClipRegionsTests"
)

target_sources(ApolloMidiClipRegionsTests PRIVATE
    tests/MidiClipRegionsSlice19BTests.cpp
    Source/Application/AppState.cpp
    Source/Application/AppState.h
    Source/Application/AppConfig.h
    Source/Project/ProjectState.cpp
    Source/Project/ProjectState.h
    Source/Project/AgentThreadState.cpp
    Source/Project/AgentThreadState.h
    Source/Project/DawToolExecutor.cpp
    Source/Project/DawToolExecutor.h
    Source/Audio/AudioEngine.cpp
    Source/Audio/AudioEngine.h
    Source/Audio/ApolloAnalogSynth.cpp
    Source/Audio/ApolloAnalogSynth.h
    Source/Audio/HybridInstrument.cpp
    Source/Audio/HybridInstrument.h
    Source/Audio/HostedPluginInstrument.cpp
    Source/Audio/HostedPluginInstrument.h
    Source/Audio/PluginHostManager.cpp
    Source/Audio/PluginHostManager.h
    Source/Audio/InstrumentCatalog.cpp
    Source/Audio/InstrumentCatalog.h
    Source/Audio/AudioTrackEngine.cpp
    Source/Audio/AudioTrackEngine.h
    Source/Audio/StemLoudnessAnalyzer.h
    Source/Audio/IndependentAudioInput.cpp
    Source/Audio/IndependentAudioInput.h
    Source/Audio/MidiPlayer.cpp
    Source/Audio/MidiPlayer.h
    Source/Audio/SimpleSynthVoice.h
    Source/Audio/SamplerInstrument.cpp
    Source/Audio/SamplerInstrument.h
    Source/Audio/SF2Instrument.cpp
    Source/Audio/SF2Instrument.h
    Source/Audio/SFZParser.cpp
    Source/Audio/SFZParser.h
    Source/Audio/SFZInstrument.cpp
    Source/Audio/SFZInstrument.h
    Source/Audio/MixerGraph.cpp
    Source/Audio/MixerGraph.h
    Source/Audio/Processors/GainProcessor.cpp
    Source/Audio/Processors/PanProcessor.cpp
    Source/Audio/Processors/MSProcessor.cpp
    Source/Audio/Processors/ClipperProcessor.h
    Source/Audio/Processors/TransientShaperProcessor.h
    Source/Audio/Processors/MultibandProcessor.h
    Source/Audio/Processors/TonalBalanceEQProcessor.cpp
    Source/Audio/TonalBalanceAnalyzer.cpp
    Source/Audio/TonalBalanceAnalyzer.h
    Source/Audio/WasapiLoopbackCapture.cpp
    Source/Audio/WasapiLoopbackCapture.h
    Source/Audio/MpcNoteRepeatEngine.cpp
    Source/Audio/MpcNoteRepeatEngine.h
    Source/Audio/MpcPadSampler.cpp
    Source/Audio/MpcPadSampler.h
    Source/Audio/MpcSampleChopper.cpp
    Source/Audio/MpcSampleChopper.h
    Source/Audio/MpcSampleCaptureEngine.cpp
    Source/Audio/MpcSampleCaptureEngine.h
    Source/Audio/AkaiMpcController.cpp
    Source/Audio/AkaiMpcController.h
    Source/Audio/ExpansionInstrumentLoader.cpp
    Source/Audio/ExpansionInstrumentLoader.h
    Source/Communication/AgentBridgeClient.cpp
    Source/Communication/AgentBridgeClient.h
    Source/Communication/Messages.h
    Source/Communication/OSCBridge.cpp
    Source/Communication/OSCBridge.h
    Source/Communication/PythonManager.cpp
    Source/Communication/PythonManager.h
    Source/UI/Agent/AgentTypes.h
    Source/UI/Agent/AgentSettingsDialog.cpp
    Source/UI/Agent/AgentSettingsDialog.h
    Source/UI/Browser/StudioBrowserComponent.cpp
    Source/UI/Browser/StudioBrowserComponent.h
    Source/UI/ExpansionBrowserPanel.cpp
    Source/UI/ExpansionBrowserPanel.h
    Source/UI/GenreSelector.cpp
    Source/UI/GenreSelector.h
    Source/UI/PromptHistoryManager.cpp
    Source/UI/PromptHistoryManager.h
    Source/UI/PromptPanel.cpp
    Source/UI/PromptPanel.h
    Source/UI/TransportComponent.cpp
    Source/UI/TransportComponent.h
    Source/UI/AudioSettingsDialog.cpp
    Source/UI/AudioSettingsDialog.h
    Source/UI/TimelineComponent.cpp
    Source/UI/TimelineComponent.h
    Source/UI/FloatingToolWindow.cpp
    Source/UI/FloatingToolWindow.h
    Source/UI/RecentFilesPanel.cpp
    Source/UI/RecentFilesPanel.h
    Source/UI/TakeLaneComponent.cpp
    Source/UI/TakeLaneComponent.h
    Source/UI/VisualizationPanel.cpp
    Source/UI/VisualizationPanel.h
    Source/UI/ApolloSynthInspector.cpp
    Source/UI/ApolloSynthInspector.h
    Source/UI/GrandInstrumentDesignerComponent.cpp
    Source/UI/GrandInstrumentDesignerComponent.h
    Source/UI/AudioStemInspector.cpp
    Source/UI/AudioStemInspector.h
    Source/UI/TrackDeviceStrip.cpp
    Source/UI/TrackDeviceStrip.h
    Source/UI/FXChainPanel.cpp
    Source/UI/FXChainPanel.h
    Source/UI/TrackList/TrackHeaderComponent.cpp
    Source/UI/TrackList/TrackHeaderComponent.h
    Source/UI/TrackList/ArrangementView.cpp
    Source/UI/TrackList/ArrangementView.h
    Source/UI/Visualization/PianoRollComponent.cpp
    Source/UI/Visualization/PianoRollComponent.h
    Source/UI/Visualization/MpcPadDeckComponent.cpp
    Source/UI/Visualization/MpcPadDeckComponent.h
    Source/UI/Visualization/MpcSampleChopComponent.cpp
    Source/UI/Visualization/MpcSampleChopComponent.h
    Source/UI/Visualization/WaveformComponent.cpp
    Source/UI/Visualization/WaveformComponent.h
    Source/UI/Visualization/SpectrumComponent.cpp
    Source/UI/Visualization/SpectrumComponent.h
    Source/UI/Visualization/GenreTheme.h
)

target_include_directories(ApolloMidiClipRegionsTests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/Source
)

target_link_libraries(ApolloMidiClipRegionsTests PRIVATE
    juce::juce_core
    juce::juce_data_structures
    juce::juce_events
    juce::juce_audio_basics
    juce::juce_audio_devices
    juce::juce_audio_formats
    juce::juce_audio_processors
    juce::juce_audio_utils
    juce::juce_dsp
    juce::juce_graphics
    juce::juce_gui_basics
    juce::juce_gui_extra
    juce::juce_osc
    PUBLIC
    juce::juce_recommended_config_flags
    juce::juce_recommended_warning_flags
)

target_compile_definitions(ApolloMidiClipRegionsTests PRIVATE
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_DIRECT2D=0
    JUCE_USE_OSC=1
    JUCE_PLUGINHOST_VST3=1
    JUCE_VST3_CAN_REPLACE_VST2=0
)

if(WIN32)
    target_compile_definitions(ApolloMidiClipRegionsTests PRIVATE _UNICODE UNICODE WIN32_LEAN_AND_MEAN JUCE_ASIO=1)
    if(MSVC)
        target_compile_options(ApolloMidiClipRegionsTests PRIVATE /utf-8)
    endif()
    target_link_libraries(ApolloMidiClipRegionsTests PRIVATE ws2_32 winmm ole32)
endif()

# ==============================================================================
# Headless C++ E2E Tests (Slice 20A: Pro Studio Mixer - G20A-01..06)
# ==============================================================================
juce_add_console_app(ApolloStudioMixerTests
    PRODUCT_NAME "ApolloStudioMixerTests"
)

target_sources(ApolloStudioMixerTests PRIVATE
    tests/StudioMixerTests.cpp
    Source/Project/ProjectState.cpp
    Source/Project/ProjectState.h
    Source/Audio/AudioEngine.cpp
    Source/Audio/AudioEngine.h
    Source/Audio/ApolloAnalogSynth.cpp
    Source/Audio/ApolloAnalogSynth.h
    Source/Audio/HybridInstrument.cpp
    Source/Audio/HybridInstrument.h
    Source/Audio/HostedPluginInstrument.cpp
    Source/Audio/HostedPluginInstrument.h
    Source/Audio/PluginHostManager.cpp
    Source/Audio/PluginHostManager.h
    Source/Audio/InstrumentCatalog.cpp
    Source/Audio/InstrumentCatalog.h
    Source/Audio/AudioTrackEngine.cpp
    Source/Audio/AudioTrackEngine.h
    Source/Audio/StemLoudnessAnalyzer.h
    Source/Audio/IndependentAudioInput.cpp
    Source/Audio/IndependentAudioInput.h
    Source/Audio/MidiPlayer.cpp
    Source/Audio/MidiPlayer.h
    Source/Audio/SimpleSynthVoice.h
    Source/Audio/SamplerInstrument.cpp
    Source/Audio/SamplerInstrument.h
    Source/Audio/SF2Instrument.cpp
    Source/Audio/SF2Instrument.h
    Source/Audio/SFZParser.cpp
    Source/Audio/SFZParser.h
    Source/Audio/SFZInstrument.cpp
    Source/Audio/SFZInstrument.h
    Source/Audio/MixerGraph.cpp
    Source/Audio/MixerGraph.h
    Source/Audio/Processors/GainProcessor.cpp
    Source/Audio/Processors/PanProcessor.cpp
    Source/Audio/Processors/MSProcessor.cpp
    Source/Audio/Processors/ClipperProcessor.h
    Source/Audio/Processors/TransientShaperProcessor.h
    Source/Audio/Processors/MultibandProcessor.h
    Source/Audio/Processors/TonalBalanceEQProcessor.cpp
    Source/Audio/MpcNoteRepeatEngine.cpp
    Source/Audio/MpcNoteRepeatEngine.h
    Source/Audio/MpcPadSampler.cpp
    Source/Audio/MpcPadSampler.h
    Source/Audio/MpcSampleChopper.cpp
    Source/Audio/MpcSampleChopper.h
    Source/Audio/AkaiMpcController.cpp
    Source/Audio/AkaiMpcController.h
    Source/Audio/ExpansionInstrumentLoader.cpp
    Source/Audio/ExpansionInstrumentLoader.h
    Source/UI/Mixer/MixerFaderLaw.h
    Source/UI/Mixer/LevelMeter.cpp
    Source/UI/Mixer/LevelMeter.h
    Source/UI/Mixer/ChannelStrip.cpp
    Source/UI/Mixer/ChannelStrip.h
    Source/UI/Mixer/MasterChannelStrip.cpp
    Source/UI/Mixer/MasterChannelStrip.h
    Source/UI/Mixer/MixerComponent.cpp
    Source/UI/Mixer/MixerComponent.h
    Source/UI/TrackList/TrackHeaderComponent.cpp
    Source/UI/TrackList/TrackHeaderComponent.h
)

target_include_directories(ApolloStudioMixerTests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/Source
)

target_link_libraries(ApolloStudioMixerTests PRIVATE
    juce::juce_core
    juce::juce_data_structures
    juce::juce_events
    juce::juce_audio_basics
    juce::juce_audio_devices
    juce::juce_audio_formats
    juce::juce_audio_processors
    juce::juce_audio_utils
    juce::juce_dsp
    juce::juce_graphics
    juce::juce_gui_basics
    juce::juce_gui_extra
    PUBLIC
    juce::juce_recommended_config_flags
    juce::juce_recommended_warning_flags
)

target_compile_definitions(ApolloStudioMixerTests PRIVATE
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_DIRECT2D=0
    JUCE_PLUGINHOST_VST3=1
    JUCE_VST3_CAN_REPLACE_VST2=0
)

if(WIN32)
    target_compile_definitions(ApolloStudioMixerTests PRIVATE _UNICODE UNICODE WIN32_LEAN_AND_MEAN JUCE_ASIO=1)
    if(MSVC)
        target_compile_options(ApolloStudioMixerTests PRIVATE /utf-8)
    endif()
    target_link_libraries(ApolloStudioMixerTests PRIVATE winmm ole32)
endif()

# ==============================================================================
# Grand Hybrid Instrument Configurator Tests (ApolloHybridInstrumentTests)
# ==============================================================================
juce_add_console_app(ApolloHybridInstrumentTests
    PRODUCT_NAME "ApolloHybridInstrumentTests"
)

target_sources(ApolloHybridInstrumentTests PRIVATE
    Source/Tests/ApolloHybridInstrumentTests.cpp
    Source/Application/AppState.cpp
    Source/Application/AppState.h
    Source/Project/ProjectState.cpp
    Source/Project/ProjectState.h
    Source/Project/AgentThreadState.cpp
    Source/Project/AgentThreadState.h
    Source/Project/DawToolExecutor.cpp
    Source/Project/DawToolExecutor.h
    Source/Audio/AudioEngine.cpp
    Source/Audio/AudioEngine.h
    Source/Audio/ApolloAnalogSynth.cpp
    Source/Audio/ApolloAnalogSynth.h
    Source/Audio/HybridInstrument.cpp
    Source/Audio/HybridInstrument.h
    Source/Audio/HostedPluginInstrument.cpp
    Source/Audio/HostedPluginInstrument.h
    Source/Audio/PluginHostManager.cpp
    Source/Audio/PluginHostManager.h
    Source/Audio/InstrumentCatalog.cpp
    Source/Audio/InstrumentCatalog.h
    Source/Audio/AudioTrackEngine.cpp
    Source/Audio/AudioTrackEngine.h
    Source/Audio/StemLoudnessAnalyzer.h
    Source/Audio/IndependentAudioInput.cpp
    Source/Audio/IndependentAudioInput.h
    Source/Audio/MidiPlayer.cpp
    Source/Audio/MidiPlayer.h
    Source/Audio/SimpleSynthVoice.h
    Source/Audio/SamplerInstrument.cpp
    Source/Audio/SamplerInstrument.h
    Source/Audio/SF2Instrument.cpp
    Source/Audio/SF2Instrument.h
    Source/Audio/SFZParser.cpp
    Source/Audio/SFZParser.h
    Source/Audio/SFZInstrument.cpp
    Source/Audio/SFZInstrument.h
    Source/Audio/MixerGraph.cpp
    Source/Audio/MixerGraph.h
    Source/Audio/Processors/GainProcessor.cpp
    Source/Audio/Processors/PanProcessor.cpp
    Source/Audio/Processors/MSProcessor.cpp
    Source/Audio/Processors/ClipperProcessor.h
    Source/Audio/Processors/TransientShaperProcessor.h
    Source/Audio/Processors/MultibandProcessor.h
    Source/Audio/Processors/TonalBalanceEQProcessor.cpp
    Source/Audio/MpcNoteRepeatEngine.cpp
    Source/Audio/MpcNoteRepeatEngine.h
    Source/Audio/MpcPadSampler.cpp
    Source/Audio/MpcPadSampler.h
    Source/Audio/MpcSampleChopper.cpp
    Source/Audio/MpcSampleChopper.h
    Source/Audio/AkaiMpcController.cpp
    Source/Audio/AkaiMpcController.h
    Source/Audio/ExpansionInstrumentLoader.cpp
    Source/Audio/ExpansionInstrumentLoader.h
    Source/UI/Mixer/MixerFaderLaw.h
    Source/UI/GrandInstrumentDesignerComponent.cpp
    Source/UI/GrandInstrumentDesignerComponent.h
)

target_include_directories(ApolloHybridInstrumentTests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/Source
)

target_link_libraries(ApolloHybridInstrumentTests PRIVATE
    juce::juce_core
    juce::juce_data_structures
    juce::juce_events
    juce::juce_audio_basics
    juce::juce_audio_devices
    juce::juce_audio_formats
    juce::juce_audio_processors
    juce::juce_audio_utils
    juce::juce_dsp
    juce::juce_graphics
    juce::juce_gui_basics
    juce::juce_gui_extra
    PUBLIC
    juce::juce_recommended_config_flags
    juce::juce_recommended_warning_flags
)

target_compile_definitions(ApolloHybridInstrumentTests PRIVATE
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_DIRECT2D=0
    JUCE_PLUGINHOST_VST3=1
    JUCE_VST3_CAN_REPLACE_VST2=0
)

if(WIN32)
    target_compile_definitions(ApolloHybridInstrumentTests PRIVATE _UNICODE UNICODE WIN32_LEAN_AND_MEAN JUCE_ASIO=1)
    if(MSVC)
        target_compile_options(ApolloHybridInstrumentTests PRIVATE /utf-8)
    endif()
    target_link_libraries(ApolloHybridInstrumentTests PRIVATE winmm ole32)
endif()

# ==============================================================================
# CTest Registration (All 13 Standalone Apollo*Tests Console Executables)
# ==============================================================================
enable_testing()

# Resolve repository root as the default CTest working directory so relative
# asset lookups (e.g. assets/soundfonts/FluidR3_GM.sf2) pass under CTest.
# In a git worktree where gitignored assets (*.sf2) reside in the primary
# checkout, fall back to the common repository root via .git/commondir.
get_filename_component(APOLLO_TEST_WORKING_DIR "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)
if(NOT EXISTS "${APOLLO_TEST_WORKING_DIR}/assets/soundfonts/FluidR3_GM.sf2"
   AND EXISTS "${APOLLO_TEST_WORKING_DIR}/.git"
   AND NOT IS_DIRECTORY "${APOLLO_TEST_WORKING_DIR}/.git")
    file(READ "${APOLLO_TEST_WORKING_DIR}/.git" APOLLO_GITDIR_LINE)
    string(STRIP "${APOLLO_GITDIR_LINE}" APOLLO_GITDIR_LINE)
    if(APOLLO_GITDIR_LINE MATCHES "^gitdir:[ \t]*(.+)$")
        set(APOLLO_WORKTREE_GITDIR "${CMAKE_MATCH_1}")
        if(NOT IS_ABSOLUTE "${APOLLO_WORKTREE_GITDIR}")
            get_filename_component(APOLLO_WORKTREE_GITDIR "${APOLLO_TEST_WORKING_DIR}/${APOLLO_WORKTREE_GITDIR}" ABSOLUTE)
        endif()
        if(EXISTS "${APOLLO_WORKTREE_GITDIR}/commondir")
            file(READ "${APOLLO_WORKTREE_GITDIR}/commondir" APOLLO_COMMONDIR_REL)
            string(STRIP "${APOLLO_COMMONDIR_REL}" APOLLO_COMMONDIR_REL)
            if(IS_ABSOLUTE "${APOLLO_COMMONDIR_REL}")
                set(APOLLO_COMMON_GIT_DIR "${APOLLO_COMMONDIR_REL}")
            else()
                get_filename_component(APOLLO_COMMON_GIT_DIR "${APOLLO_WORKTREE_GITDIR}/${APOLLO_COMMONDIR_REL}" ABSOLUTE)
            endif()
            get_filename_component(APOLLO_COMMON_REPO_ROOT "${APOLLO_COMMON_GIT_DIR}/.." ABSOLUTE)
            if(EXISTS "${APOLLO_COMMON_REPO_ROOT}/assets/soundfonts/FluidR3_GM.sf2")
                set(APOLLO_TEST_WORKING_DIR "${APOLLO_COMMON_REPO_ROOT}")
            endif()
        endif()
    endif()
endif()

add_test(NAME ApolloMpcHardwareTests
    COMMAND $<TARGET_FILE:ApolloMpcHardwareTests>
    WORKING_DIRECTORY "${APOLLO_TEST_WORKING_DIR}"
)
add_test(NAME ApolloTonalBalanceTests
    COMMAND $<TARGET_FILE:ApolloTonalBalanceTests>
    WORKING_DIRECTORY "${APOLLO_TEST_WORKING_DIR}"
)
add_test(NAME ApolloMpcSlice2ATests
    COMMAND $<TARGET_FILE:ApolloMpcSlice2ATests>
    WORKING_DIRECTORY "${APOLLO_TEST_WORKING_DIR}"
)
add_test(NAME ApolloMpcSlice2BTests
    COMMAND $<TARGET_FILE:ApolloMpcSlice2BTests>
    WORKING_DIRECTORY "${APOLLO_TEST_WORKING_DIR}"
)
add_test(NAME ApolloAudioTrackTests
    COMMAND $<TARGET_FILE:ApolloAudioTrackTests>
    WORKING_DIRECTORY "${APOLLO_TEST_WORKING_DIR}"
)
add_test(NAME ApolloAgentSlice1Tests
    COMMAND $<TARGET_FILE:ApolloAgentSlice1Tests>
    WORKING_DIRECTORY "${APOLLO_TEST_WORKING_DIR}"
)
add_test(NAME ApolloLifecycleAndLiveMixTests
    COMMAND $<TARGET_FILE:ApolloLifecycleAndLiveMixTests>
    WORKING_DIRECTORY "${APOLLO_TEST_WORKING_DIR}"
)
add_test(NAME ApolloStemChop16PadsTests
    COMMAND $<TARGET_FILE:ApolloStemChop16PadsTests>
    WORKING_DIRECTORY "${APOLLO_TEST_WORKING_DIR}"
)
add_test(NAME ApolloPerTrackKitsRecTests
    COMMAND $<TARGET_FILE:ApolloPerTrackKitsRecTests>
    WORKING_DIRECTORY "${APOLLO_TEST_WORKING_DIR}"
)
add_test(NAME ApolloPianoRollUxTests
    COMMAND $<TARGET_FILE:ApolloPianoRollUxTests>
    WORKING_DIRECTORY "${APOLLO_TEST_WORKING_DIR}"
)
add_test(NAME ApolloMidiClipRegionsTests
    COMMAND $<TARGET_FILE:ApolloMidiClipRegionsTests>
    WORKING_DIRECTORY "${APOLLO_TEST_WORKING_DIR}"
)
add_test(NAME ApolloStudioMixerTests
    COMMAND $<TARGET_FILE:ApolloStudioMixerTests>
    WORKING_DIRECTORY "${APOLLO_TEST_WORKING_DIR}"
)
add_test(NAME ApolloHybridInstrumentTests
    COMMAND $<TARGET_FILE:ApolloHybridInstrumentTests>
    WORKING_DIRECTORY "${APOLLO_TEST_WORKING_DIR}"
)

# ==============================================================================
# Summary
# ==============================================================================

message(STATUS "")
message(STATUS "=== Multimodal AI Music Generator ===")
message(STATUS "Version:     ${PROJECT_VERSION}")
message(STATUS "JUCE:        ${JUCE_DIR}")
message(STATUS "Build Type:  ${CMAKE_BUILD_TYPE}")
message(STATUS "Platform:    ${CMAKE_SYSTEM_NAME}")
message(STATUS "CTest CWD:   ${APOLLO_TEST_WORKING_DIR}")
message(STATUS "")
