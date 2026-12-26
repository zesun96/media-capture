# CameraCapture v1.7.4 clears m_isRunning when ReadSample fails. Its stop()
# then skips joining the finished worker, so std::thread destruction terminates
# the process. Compile a corrected copy without changing the dependency checkout.
function(media_capture_configure_msmf)
  set(source "${MEDIA_CAPTURE_CAMERA_CAPTURE_SOURCE_DIR}/src/ccap_imp_windows_msmf.cpp")
  if(NOT EXISTS "${source}")
    return()
  endif()
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${source}")
  file(READ "${source}" original)
  set(old [=[    if (!m_isRunning) {
        return;
    }

    m_shouldStop = true;]=])
  set(new [=[    if (!m_isRunning) {
        if (m_readThread.joinable()) {
            m_readThread.join();
        }
        return;
    }

    m_shouldStop = true;]=])
  string(REPLACE "${old}" "${new}" fixed "${original}")
  # Requesting RGB32 directly can keep the camera's default resolution.
  # Select the native input first, then let the reader negotiate conversion.
  set(old [=[    std::vector<GUID> subtypesToTry;
    appendUniqueSubtype(subtypesToTry, preferredSubtypeForPixelFormat(preferredPixelFormat));]=])
  set(new [=[    // Readers that reject native input can still accept the converted output below.
    (void)m_sourceReader->SetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM,
                                             nullptr, selected->mediaType);

]=])
  if(NOT fixed MATCHES "selected->mediaType")
    string(REPLACE "${old}" "${new}${old}" fixed "${fixed}")
  endif()
  if(fixed STREQUAL original)
    return()
  endif()
  set(output "${CMAKE_CURRENT_BINARY_DIR}/ccap_imp_windows_msmf.cpp")
  file(CONFIGURE OUTPUT "${output}" CONTENT "${fixed}" @ONLY)
  get_target_property(sources ccap SOURCES)
  list(TRANSFORM sources REPLACE "^(.*/)?ccap_imp_windows_msmf[.]cpp$" "${output}")
  set_property(TARGET ccap PROPERTY SOURCES "${sources}")
  target_include_directories(ccap PRIVATE "${MEDIA_CAPTURE_CAMERA_CAPTURE_SOURCE_DIR}/src")
endfunction()
