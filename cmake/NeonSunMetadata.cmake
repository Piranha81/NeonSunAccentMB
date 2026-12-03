get_target_property(neonsun_product ${neonsun_target} JUCE_PRODUCT_NAME)
get_target_property(neonsun_bundle ${neonsun_target} JUCE_BUNDLE_ID)
get_target_property(neonsun_au_manufacturer ${neonsun_target} JUCE_PLUGIN_MANUFACTURER_CODE)
get_target_property(neonsun_au_subtype ${neonsun_target} JUCE_PLUGIN_CODE)

file(GENERATE OUTPUT "${PROJECT_BINARY_DIR}/neonsun-$<CONFIG>.json" CONTENT
"{
  \"id\": \"${neonsun_id}\",
  \"prefix\": \"${neonsun_prefix}\",
  \"product\": \"${neonsun_product}\",
  \"version\": \"${PROJECT_VERSION}\",
  \"platform\": \"${neonsun_platform}\",
  \"artifactRoot\": \"${neonsun_target}_artefacts/$<CONFIG>\",
  \"bundleId\": \"${neonsun_bundle}\",
  \"lv2\": \"${neonsun_lv2}\",
  \"au\": {\"type\": \"aufx\", \"manufacturer\": \"${neonsun_au_manufacturer}\", \"subtype\": \"${neonsun_au_subtype}\"},
  \"standalone\": ${neonsun_standalone}
}
")

set(notices "${PROJECT_BINARY_DIR}/ThirdPartyNotices.txt")
file(WRITE "${notices}" "${neonsun_product} ${PROJECT_VERSION}\n\n")
set(licenses
    "${juce_SOURCE_DIR}/LICENSE.md"
    "${juce_SOURCE_DIR}/modules/juce_audio_processors_headless/format_types/VST3_SDK/LICENSE.txt"
)
if(EXISTS "${PROJECT_SOURCE_DIR}/LICENSE")
    list(INSERT licenses 0 "${PROJECT_SOURCE_DIR}/LICENSE")
endif()
if(neonsun_platform STREQUAL "Linux")
    foreach(component IN ITEMS lv2 lilv serd sord sratom)
        list(APPEND licenses
            "${juce_SOURCE_DIR}/modules/juce_audio_processors_headless/format_types/LV2_SDK/${component}/COPYING")
    endforeach()
endif()
if(NEONSUN_BUILD_CLAP)
    list(APPEND licenses
        "${neonsun_clap_source}/LICENSE.md"
        "${neonsun_clap_source}/clap-libs/clap/LICENSE"
        "${neonsun_clap_source}/clap-libs/clap-helpers/LICENSE")
endif()
foreach(license IN LISTS licenses)
    file(READ "${license}" license_text)
    file(APPEND "${notices}" "${license_text}\n\n")
endforeach()
