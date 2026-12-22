if(CONFIG_SHIELD_ZEN_LEFT OR CONFIG_SHIELD_ZEN_RIGHT)
  zephyr_library()
  zephyr_include_directories(${CMAKE_CURRENT_SOURCE_DIR}/include)
  zephyr_include_directories(${CMAKE_CURRENT_SOURCE_DIR}/drivers/iqs7211e/include)
  # zmk/app's own include dir (drivers/input_processor.h, zmk/*.h, ...) isn't
  # inherited automatically by out-of-tree modules.
  zephyr_include_directories(${APPLICATION_SOURCE_DIR}/include)
  zephyr_library_sources(src/board.c src/mini_trackpad_init_reg.c src/zen_pointer_settings.c src/zen_config_codec.c
                         src/zen_pointer_rotate.c
                         drivers/zen_input_processor/src/zen_input_processor_live_scale.c
                         drivers/zen_input_processor/src/zen_input_processor_auto_mouse.c)
  # ZMK emits no layer event when &mo takes over an already active AML layer.
  if(CONFIG_DT_HAS_ZEN_INPUT_PROCESSOR_AUTO_MOUSE_ENABLED AND
     (NOT CONFIG_ZMK_SPLIT OR CONFIG_ZMK_SPLIT_ROLE_CENTRAL))
    zephyr_library_sources(drivers/zen_input_processor/src/zen_aml_dispatch.c
                           drivers/zen_input_processor/src/aml_keypress_exit_rules.c
                           drivers/zen_input_processor/src/zen_punctuation.c)
    zephyr_link_libraries(-Wl,--wrap=zmk_keymap_layer_activate
                          -Wl,--wrap=zmk_behavior_invoke_binding)
  endif()
  # Both halves: Zephyr's default fatal handler spins forever with interrupts
  # locked and there's no watchdog, so a faulting half stays dead until someone
  # cycles its power switch. See the comment at the top of the file.
  zephyr_library_sources(src/zen_fault_recovery.c)
  # See Kconfig: central-or-standalone only, and never alongside ZMK Studio,
  # which listens on the same UART.
  zephyr_library_sources_ifdef(CONFIG_ZEN_CONFIG_BRIDGE src/zen_config_serial_bridge.c)
  # The same bridge over BLE. Shares every handler with the serial one; only
  # the carrier differs. See src/zen_config_gatt_bridge.c.
  zephyr_library_sources_ifdef(CONFIG_ZEN_CONFIG_GATT_BRIDGE src/zen_config_gatt_bridge.c)
  # &zen_unlock. Only where something can be locked, which is the GATT
  # carrier; the cable never is.
  zephyr_library_sources_ifdef(CONFIG_ZEN_CONFIG_GATT_BRIDGE src/zen_unlock.c)
  # On wherever the Configurator bridge is, which is the split central.
  # The combo slots also need the patch on E24-GH/zmk v0.3-zen; see docs/zmk-fork.md.
  zephyr_library_sources_ifdef(CONFIG_ZEN_RUNTIME_COMBO src/zen_combo_settings.c)
  zephyr_library_sources_ifdef(CONFIG_ZEN_RUNTIME_MACRO src/zen_macro.c)
  zephyr_library_sources_ifdef(CONFIG_PMW3610_ALT drivers/pmw3610_alt/src/pmw3610.c)
  zephyr_library_sources_ifdef(CONFIG_IQS7211E drivers/iqs7211e/src/iqs7211e.c drivers/iqs7211e/src/iqs7211e_reg.c)
  # Only built by a target that selects the zen-lcd-status snippet. The LCD is
  # an optional build, not part of what ships -- see docs/lcd-build.md.
  zephyr_library_sources_ifdef(CONFIG_ZEN_LCD_STATUS_SCREEN
    src/zen_lcd_status_screen.c
    src/zen_dot_fonts.c
    src/zen_font_unscii_8x16.c
  )
endif()
