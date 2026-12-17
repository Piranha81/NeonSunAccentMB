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
