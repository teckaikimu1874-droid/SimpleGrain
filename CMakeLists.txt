cmake_minimum_required(VERSION 3.22)
project(SimpleGrain VERSION 0.1.0)
set(CMAKE_CXX_STANDARD 17)
include(FetchContent)
FetchContent_Declare(JUCE GIT_REPOSITORY https://github.com/juce-framework/JUCE.git GIT_TAG 8.0.4)
FetchContent_MakeAvailable(JUCE)

juce_add_plugin(SimpleGrain
    PRODUCT_NAME "SimpleGrain"
    COMPANY_NAME "MyPlugins"
    PLUGIN_MANUFACTURER_CODE Mypl
    PLUGIN_CODE Sgfx
    IS_SYNTH FALSE
    NEEDS_MIDI_INPUT FALSE
    VST3_CATEGORIES Fx
    FORMATS VST3 AU Standalone)

juce_generate_juce_header(SimpleGrain)
target_sources(SimpleGrain PRIVATE Plugin.cpp)
target_compile_definitions(SimpleGrain PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_VST3_CAN_REPLACE_VST2=0)
target_link_libraries(SimpleGrain PRIVATE juce::juce_audio_utils PUBLIC juce::juce_recommended_config_flags)
if(MSVC)
    target_compile_options(SimpleGrain PUBLIC /utf-8)
endif()
