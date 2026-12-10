# Based on https://gitlab.kitware.com/cmake/cmake/-/blob/master/Packaging/CMakeDMGSetup.scpt
#
# Laying out the window needs a Finder that answers Apple events. Measured once:
# a run with nobody at the console left temp.dmg written at 117 MB while
# osascript waited five minutes, because the package blocks on that script. So
# probe first and keep everything that does not need Finder.
#
# The probe is about the machine, not about the calling session: a shell over SSH
# reaches a Finder that is already running and the layout is applied correctly.
# What blocks is starting a Finder on a machine with no console session.
#
# tools/macos-dmg/lumax-dmg.command signs a throwaway file before building, so it stops
# when the keychain cannot sign rather than when the session is named wrongly. This guard
# is the fallback for callers that reach cpack another way, such as driving
# scripts/macos_build.sh directly or through CI.
on run argv
  set image_name to item 1 of argv

  if not my finder_is_reachable() then
    log "dmg-finder-layout: no reachable Finder, leaving CPack's default layout"
    my hide_applications_link(image_name)
    return
  end if

  tell application "Finder"
  tell disk image_name

    -- wait for the image to finish mounting
    set open_attempts to 0
    repeat while open_attempts < 4
      try
        open
          delay 1
          set open_attempts to 5
        close
      on error errStr number errorNumber
        set open_attempts to open_attempts + 1
        delay 10
      end try
    end repeat
    delay 5

    -- open the image the first time and save a DS_Store with just
    -- background and icon setup
    open
      set current view of container window to icon view
      set theViewOptions to the icon view options of container window
      set arrangement of theViewOptions to not arranged
      set icon size of theViewOptions to 128
      set text size of theViewOptions to 16
    close

    -- next setup the position of the app and Applications symlink
    -- plus hide all the window decoration
    open
      update without registering applications
      tell container window
        set sidebar width to 0
        set statusbar visible to false
        set toolbar visible to false
        set the bounds to { 400, 100, 900, 465 }
        set position of item "Install Lumax.app" to { 250, 200 }
      end tell
      update without registering applications
    close

  end tell
  try
    do shell script "chflags -h hidden " & quoted form of ("/Volumes/" & image_name & "/Applications")
  end try
  delay 1
end tell
end run

-- Report whether Finder can be scripted from here.
--
-- A running Finder is checked first because starting one on a machine with no
-- console session is what made the package wait forever. A bounded Apple event
-- probe then confirms that events actually reach it.
on finder_is_reachable()
  -- Two traps here, both found by running it: `running` is an application
  -- property, so it cannot name a variable, and comparing the result of
  -- `do shell script` inline inside an `if` binds differently than the same
  -- expression assigned to a variable first.
  try
    set finder_state to do shell script "pgrep -x Finder >/dev/null 2>&1 && echo running"
    if finder_state is not "running" then
      return false
    end if
  on error
    return false
  end try

  try
    with timeout of 20 seconds
      tell application "Finder" to get name
    end timeout
    return true
  on error
    return false
  end try
end finder_is_reachable

-- Hide the Applications symlink without needing Finder.
--
-- image_name: name of the mounted disk image.
on hide_applications_link(image_name)
  try
    do shell script "chflags -h hidden " & quoted form of ("/Volumes/" & image_name & "/Applications")
  end try
end hide_applications_link