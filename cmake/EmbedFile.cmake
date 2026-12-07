# sandloader_embed_file(<input> <output>)
# Writes the bytes of <input> as a comma-separated list of hex literals to <output>, for use as
#   const std::uint8_t data[]{
#   #include "<output>"
#   };
# The configure step re-runs when <input> changes.
function(sandloader_embed_file input output)
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${input}")
  file(READ "${input}" bytes HEX)
  string(REGEX REPLACE "(..)" "0x\\1," bytes "${bytes}")
  file(CONFIGURE OUTPUT "${output}" CONTENT "${bytes}" @ONLY)
endfunction()
