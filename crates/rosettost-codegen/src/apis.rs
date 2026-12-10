use std::fmt::Write as _;

pub fn emit_known_api_fn(out: &mut String, sym: &str) {
    if crate::gui_glue::defines(sym) && !crate::gui_glue::GUI_OVERRIDES.contains(&sym) {
        return; // the GUI glue defines it with RT_GUI_API
    }
    if let Some(body) = crate::sys_glue::api_body(sym) {
        writeln!(
            out,
            "void {sym}(CpuState *c) {{\n    (void)c;\n    {body}\n}}\n"
        )
        .unwrap();
        return;
    }
    if crate::crt_glue::emit_crt_api_fn(out, sym) {
        return;
    }
    if let Some(body) = crate::eh_glue::eh_api_body(sym) {
        writeln!(out, "void {sym}(CpuState *c) {{\n    (void)c;{body}\n}}\n").unwrap();
        return;
    }
    let body = match sym {
        "rt_api_exit_process" => {
            "rt_detach_dlls(); fflush(NULL); rt_run_exit_hook(); _exit((int)(uint32_t)c->rcx);"
        }
        // With the CRT glue, exit() runs the guest's atexit handlers first, as Windows does.
        "rt_api_crt_exit" => {
            "\n#ifdef RT_CRT_GLUE\n    rt_crt_exit(c, (int)(uint32_t)c->rcx);\n#else\n    rt_detach_dlls(); exit((int)(uint32_t)c->rcx);\n#endif"
        }
        "rt_api_sleep" => "rt_win_sleep((uint32_t)c->rcx);",
        "rt_api_get_tick_count" => "c->rax = (uint32_t)rt_tick_count_ms();",
        "rt_api_get_tick_count64" => "c->rax = rt_tick_count_ms();",
        "rt_api_get_current_process_id" => "c->rax = (uint64_t)(uint32_t)getpid();",
        "rt_api_get_current_thread_id" => "c->rax = rt_thread_id();",
        "rt_api_get_current_process" => "c->rax = ~0ULL;",
        "rt_api_get_current_thread" => "c->rax = (uint64_t)-2LL;",
        "rt_api_get_last_error" => "c->rax = (uint64_t)g_last_error;",
        "rt_api_set_last_error" => "g_last_error = (uint32_t)c->rcx;",
        "rt_api_return_zero" => "c->rax = 0;",
        "rt_api_return_one" => "c->rax = 1;",
        "rt_api_is_processor_feature_present" => "c->rax = rt_processor_feature((uint32_t)c->rcx);",
        "rt_api_encode_pointer" => "c->rax = c->rcx;",
        "rt_api_output_debug_a" => "if (c->rcx) fputs((const char*)(uintptr_t)c->rcx, stderr);",
        "rt_api_output_debug_w" => {
            "char _b[1024]; if (c->rcx && rt_utf16_to_utf8((const uint16_t*)(uintptr_t)c->rcx, _b, sizeof(_b))) fputs(_b, stderr);"
        }
        "rt_api_get_utf8_cp" => "c->rax = 65001ULL;",
        "rt_api_get_default_lcid" => "c->rax = 0x0409ULL;",
        "rt_api_query_performance_counter" => {
            "if (c->rcx) wr64(c->rcx, rt_monotonic_ns()); c->rax = 1;"
        }
        "rt_api_query_performance_frequency" => {
            "if (c->rcx) wr64(c->rcx, 1000000000ULL); c->rax = 1;"
        }
        "rt_api_get_system_time_as_file_time" => {
            "rt_win_get_system_time_as_ft((uint64_t*)(uintptr_t)c->rcx);"
        }
        "rt_api_get_system_time" => "rt_win_get_system_time((uint16_t*)(uintptr_t)c->rcx);",
        "rt_api_system_time_to_file_time" => {
            "c->rax = rt_win_systime_to_ft((const uint16_t*)(uintptr_t)c->rcx, (uint64_t*)(uintptr_t)c->rdx);"
        }
        "rt_api_file_time_to_system_time" => {
            "c->rax = rt_win_ft_to_systime((const uint64_t*)(uintptr_t)c->rcx, (uint16_t*)(uintptr_t)c->rdx);"
        }
        "rt_api_system_time_to_local" => {
            "c->rax = rt_win_systime_to_local((const uint16_t*)(uintptr_t)c->rdx, (uint16_t*)(uintptr_t)c->r8);"
        }
        "rt_api_get_tz_info" => "c->rax = rt_win_get_tz_info((void*)(uintptr_t)c->rcx);",
        "rt_api_get_system_info" => "rt_win_get_system_info((void*)(uintptr_t)c->rcx);",

        // --- StdIO & Console ---
        "rt_api_get_std_handle" => "c->rax = rt_win_get_std_handle((int32_t)(uint32_t)c->rcx);",
        "rt_api_set_std_handle" => {
            "c->rax = rt_win_set_std_handle((int32_t)(uint32_t)c->rcx, c->rdx);"
        }
        "rt_api_get_console_mode" => {
            "c->rax = rt_win_get_console_mode(c->rcx, (uint32_t*)(uintptr_t)c->rdx);"
        }
        "rt_api_set_console_mode" => "c->rax = rt_win_set_console_mode(c->rcx, (uint32_t)c->rdx);",
        "rt_api_get_console_sbi" => {
            "c->rax = rt_win_get_console_sbi(c->rcx, (void*)(uintptr_t)c->rdx);"
        }
        "rt_api_write_console_w" => {
            "c->rax = rt_win_write_console_w(c->rcx, (const uint16_t*)(uintptr_t)c->rdx, (uint32_t)c->r8, (uint32_t*)(uintptr_t)c->r9);"
        }
        "rt_api_read_console_w" => {
            "c->rax = rt_win_read_console_w(c->rcx, (uint16_t*)(uintptr_t)c->rdx, (uint32_t)c->r8, (uint32_t*)(uintptr_t)c->r9);"
        }

        // --- File I/O ---
        "rt_api_write_file" => {
            "c->rax = rt_win_write_file(c->rcx, (const void*)(uintptr_t)c->rdx, (uint32_t)c->r8, (uint32_t*)(uintptr_t)c->r9, (void*)(uintptr_t)rd64(c->rsp + 0x20));"
        }
        "rt_api_read_file" => {
            "c->rax = rt_win_read_file(c->rcx, (void*)(uintptr_t)c->rdx, (uint32_t)c->r8, (uint32_t*)(uintptr_t)c->r9, (void*)(uintptr_t)rd64(c->rsp + 0x20));"
        }
        // CreateFile(name, access, share, lpSecurityAttributes, disposition, flags, template):
        // SECURITY_ATTRIBUTES.bInheritHandle (offset 16) makes the handle inheritable.
        "rt_api_create_file_a" => {
            "c->rax = rt_win_create_file_ex((const char*)(uintptr_t)c->rcx, (uint32_t)c->rdx, (uint32_t)c->r8, (uint32_t)rd64(c->rsp + 0x20), (uint32_t)rd64(c->rsp + 0x28)); if (c->r9 && rd32(c->r9 + 16) && rt_handle_to_fd(c->rax) >= 0) rt_fd_set_inherit(rt_handle_to_fd(c->rax), true);"
        }
        "rt_api_create_file_w" => {
            "c->rax = rt_win_create_file_ex_w((const uint16_t*)(uintptr_t)c->rcx, (uint32_t)c->rdx, (uint32_t)c->r8, (uint32_t)rd64(c->rsp + 0x20), (uint32_t)rd64(c->rsp + 0x28)); if (c->r9 && rd32(c->r9 + 16) && rt_handle_to_fd(c->rax) >= 0) rt_fd_set_inherit(rt_handle_to_fd(c->rax), true);"
        }
        "rt_api_close_handle" => "c->rax = rt_win_close_handle(c->rcx);",
        "rt_api_get_file_size" => {
            "c->rax = rt_win_get_file_size(c->rcx, (uint32_t*)(uintptr_t)c->rdx);"
        }
        "rt_api_get_file_size_ex" => {
            "c->rax = rt_win_get_file_size_ex(c->rcx, (int64_t*)(uintptr_t)c->rdx);"
        }
        "rt_api_set_file_pointer" => {
            "c->rax = rt_win_set_file_pointer(c->rcx, (int32_t)(uint32_t)c->rdx, (int32_t*)(uintptr_t)c->r8, (uint32_t)c->r9);"
        }
        "rt_api_set_file_pointer_ex" => {
            "c->rax = rt_win_set_file_pointer_ex(c->rcx, (int64_t)c->rdx, (int64_t*)(uintptr_t)c->r8, (uint32_t)c->r9);"
        }
        "rt_api_set_end_of_file" => "c->rax = rt_win_set_end_of_file(c->rcx);",
        "rt_api_set_file_time" => {
            "c->rax = rt_win_set_file_time(c->rcx, (const uint64_t*)(uintptr_t)c->r8, (const uint64_t*)(uintptr_t)c->r9);"
        }
        "rt_api_delete_file_a" => "c->rax = rt_win_delete_file_a((const char*)(uintptr_t)c->rcx);",
        "rt_api_delete_file_w" => {
            "c->rax = rt_win_delete_file_w((const uint16_t*)(uintptr_t)c->rcx);"
        }
        "rt_api_create_directory_a" => {
            "c->rax = rt_win_create_directory_a((const char*)(uintptr_t)c->rcx);"
        }
        "rt_api_create_directory_w" => {
            "c->rax = rt_win_create_directory_w((const uint16_t*)(uintptr_t)c->rcx);"
        }
        "rt_api_flush_file_buffers" => "c->rax = rt_win_flush_file_buffers(c->rcx);",
        "rt_api_get_file_type" => "c->rax = rt_win_get_file_type(c->rcx);",
        "rt_api_get_full_path_name_w" => {
            "c->rax = rt_win_get_full_path_name_w((const uint16_t*)(uintptr_t)c->rcx, (uint32_t)c->rdx, (uint16_t*)(uintptr_t)c->r8, (uint64_t*)(uintptr_t)c->r9);"
        }
        "rt_api_get_temp_path_w" => {
            "c->rax = rt_win_get_temp_path_w((uint32_t)c->rcx, (uint16_t*)(uintptr_t)c->rdx);"
        }
        "rt_api_lock_file_ex" => {
            "c->rax = rt_win_lock_file_ex(c->rcx, (uint32_t)c->rdx, (uint32_t)c->r9, (uint32_t)rd64(c->rsp + 0x20), (const void*)(uintptr_t)rd64(c->rsp + 0x28));"
        }
        "rt_api_unlock_file_ex" => {
            "c->rax = rt_win_unlock_file_ex(c->rcx, (uint32_t)c->r8, (uint32_t)c->r9, (const void*)(uintptr_t)rd64(c->rsp + 0x20));"
        }

        // --- File Mapping ---
        // CreateFileMapping(hFile, lpAttributes, flProtect, dwMaximumSizeHigh, dwMaximumSizeLow,
        // lpName): SECURITY_ATTRIBUTES.bInheritHandle (offset 16) makes the handle inheritable.
        "rt_api_create_file_mapping_w" => {
            "char _n[512]; const uint16_t *_wn = (const uint16_t*)(uintptr_t)rd64(c->rsp + 0x28); if (_wn && !rt_utf16_to_utf8(_wn, _n, sizeof(_n))) { g_last_error = 206; c->rax = 0; } else c->rax = rt_win_create_file_mapping_ex(c->rcx, (uint32_t)c->r8, (uint32_t)c->r9, (uint32_t)rd64(c->rsp + 0x20), _wn ? _n : NULL); rt_map_inherit_from_sa(c->rax, c->rdx);"
        }
        "rt_api_create_file_mapping_a" => {
            "c->rax = rt_win_create_file_mapping_ex(c->rcx, (uint32_t)c->r8, (uint32_t)c->r9, (uint32_t)rd64(c->rsp + 0x20), (const char*)(uintptr_t)rd64(c->rsp + 0x28)); rt_map_inherit_from_sa(c->rax, c->rdx);"
        }
        "rt_api_open_file_mapping_a" => {
            "c->rax = rt_win_open_file_mapping((uint32_t)c->rcx, (const char*)(uintptr_t)c->r8); if (c->rax) rt_map_set_inherit(c->rax, (uint32_t)c->rdx != 0);"
        }
        "rt_api_open_file_mapping_w" => {
            "char _n[512]; const uint16_t *_wn = (const uint16_t*)(uintptr_t)c->r8; if (!_wn || !rt_utf16_to_utf8(_wn, _n, sizeof(_n))) { g_last_error = 87; c->rax = 0; } else { c->rax = rt_win_open_file_mapping((uint32_t)c->rcx, _n); if (c->rax) rt_map_set_inherit(c->rax, (uint32_t)c->rdx != 0); }"
        }
        "rt_api_map_view_of_file" => {
            "c->rax = rt_win_map_view_of_file(c->rcx, (uint32_t)c->rdx, (uint32_t)c->r8, (uint32_t)c->r9, (size_t)rd64(c->rsp + 0x20));"
        }
        "rt_api_unmap_view_of_file" => {
            "c->rax = rt_win_unmap_view_of_file((void*)(uintptr_t)c->rcx);"
        }
        "rt_api_flush_view_of_file" => {
            "c->rax = rt_win_flush_view_of_file((void*)(uintptr_t)c->rcx, (size_t)c->rdx);"
        }

        // --- Heap & Virtual Memory ---
        "rt_api_get_process_heap" => "c->rax = 0x524F534548454150ULL;",
        "rt_api_heap_alloc" => "c->rax = rt_win_heap_alloc((uint32_t)c->rdx, (size_t)c->r8);",
        "rt_api_heap_realloc" => {
            "c->rax = rt_win_heap_realloc((uint32_t)c->rdx, (void*)(uintptr_t)c->r8, (size_t)c->r9);"
        }
        "rt_api_heap_free" => "c->rax = rt_win_heap_free((void*)(uintptr_t)c->r8);",
        "rt_api_heap_size" => "c->rax = rt_win_heap_size((void*)(uintptr_t)c->r8);",
        "rt_api_virtual_alloc" => {
            "c->rax = rt_win_virtual_alloc((void*)(uintptr_t)c->rcx, (size_t)c->rdx, (uint32_t)c->r8, (uint32_t)c->r9);"
        }
        // shortcut: only the GetCurrentProcess() pseudo handle reaches this process; any other
        // handle, one OpenProcess gave for this process included, gets ERROR_ACCESS_DENIED.
        "rt_api_virtual_alloc_ex" => {
            "if (c->rcx != ~0ULL) { g_last_error = 5; c->rax = 0; } else c->rax = rt_win_virtual_alloc((void*)(uintptr_t)c->rdx, (size_t)c->r8, (uint32_t)c->r9, (uint32_t)rd64(c->rsp + 0x20));"
        }
        "rt_api_virtual_free" => {
            "c->rax = rt_win_virtual_free((void*)(uintptr_t)c->rcx, (size_t)c->rdx, (uint32_t)c->r8);"
        }
        "rt_api_virtual_protect" => {
            "c->rax = rt_win_virtual_protect((void*)(uintptr_t)c->rcx, (size_t)c->rdx, (uint32_t)c->r8, (uint32_t*)(uintptr_t)c->r9);"
        }
        "rt_api_virtual_query" => {
            "c->rax = rt_win_virtual_query((const void*)(uintptr_t)c->rcx, (void*)(uintptr_t)c->rdx, (size_t)c->r8);"
        }

        // --- Process & Environment ---
        "rt_api_get_command_line_a" => {
            "c->rax = (uint64_t)(uintptr_t)(g_cmdline_a ? g_cmdline_a : \"\");"
        }
        "rt_api_get_command_line_w" => {
            "c->rax = (uint64_t)(uintptr_t)(g_cmdline_w ? g_cmdline_w : (const uint16_t*)L\"\");"
        }
        "rt_api_get_startup_info_w" => "rt_win_get_startup_info_w((void*)(uintptr_t)c->rcx);",
        "rt_api_get_environment_variable_a" => {
            "c->rax = rt_win_get_env_a((const char*)(uintptr_t)c->rcx, (char*)(uintptr_t)c->rdx, (uint32_t)c->r8);"
        }
        "rt_api_get_env_strings_w" => "c->rax = rt_win_get_env_strings_w();",
        "rt_api_free_env_strings_w" => "free((void*)(uintptr_t)c->rcx); c->rax = 1;",
        "rt_api_get_current_directory_a" => {
            "c->rax = rt_win_get_cwd_a((uint32_t)c->rcx, (char*)(uintptr_t)c->rdx);"
        }
        "rt_api_get_current_directory_w" => {
            "c->rax = rt_win_get_cwd_w((uint32_t)c->rcx, (uint16_t*)(uintptr_t)c->rdx);"
        }
        "rt_api_set_current_directory_a" => {
            "c->rax = rt_win_set_cwd_a((const char*)(uintptr_t)c->rcx);"
        }
        "rt_api_set_current_directory_w" => {
            "c->rax = rt_win_set_cwd_w((const uint16_t*)(uintptr_t)c->rcx);"
        }
        "rt_api_get_module_handle_a" => {
            "c->rax = rt_win_get_module_handle_a((const char*)(uintptr_t)c->rcx);"
        }
        "rt_api_get_module_handle_w" => {
            "c->rax = rt_win_get_module_handle_w((const uint16_t*)(uintptr_t)c->rcx);"
        }
        "rt_api_get_module_handle_ex_w" => {
            "c->rax = rt_win_get_module_handle_ex_w((uint32_t)c->rcx, (const uint16_t*)(uintptr_t)c->rdx, (uint64_t*)(uintptr_t)c->r8);"
        }
        "rt_api_get_module_file_name_w" => {
            "c->rax = rt_win_get_module_file_name_w((uint16_t*)(uintptr_t)c->rdx, (uint32_t)c->r8);"
        }

        // --- Sync & Threading ---
        "rt_api_init_critical_section" => "rt_win_init_cs((void*)(uintptr_t)c->rcx); c->rax = 1;",
        "rt_api_enter_critical_section" => "rt_win_enter_cs((void*)(uintptr_t)c->rcx);",
        "rt_api_try_enter_critical_section" => {
            "c->rax = rt_win_try_enter_cs((void*)(uintptr_t)c->rcx);"
        }
        "rt_api_leave_critical_section" => "rt_win_leave_cs((void*)(uintptr_t)c->rcx);",
        "rt_api_delete_critical_section" => "rt_win_delete_cs((void*)(uintptr_t)c->rcx);",
        "rt_api_init_srw_lock" => {
            "if (c->rcx) { uint64_t _z = 0; memcpy((void*)(uintptr_t)c->rcx, &_z, RT_PTR_SLOT); }"
        }
        "rt_api_acquire_srw_exclusive" => "rt_win_acquire_srw((void*)(uintptr_t)c->rcx);",
        "rt_api_try_acquire_srw_exclusive" => {
            "c->rax = rt_win_try_acquire_srw((void*)(uintptr_t)c->rcx);"
        }
        "rt_api_release_srw_exclusive" => "rt_win_release_srw((void*)(uintptr_t)c->rcx);",
        "rt_api_init_slist_head" => "if (c->rcx) memset((void*)(uintptr_t)c->rcx, 0, 16);",
        "rt_api_push_slist" => {
            "c->rax = rt_win_push_slist((void*)(uintptr_t)c->rcx, (void*)(uintptr_t)c->rdx);"
        }
        "rt_api_flush_slist" => "c->rax = rt_win_flush_slist((void*)(uintptr_t)c->rcx);",
        "rt_api_tls_alloc" => "c->rax = rt_win_tls_alloc();",
        "rt_api_tls_free" => "c->rax = rt_win_tls_free((uint32_t)c->rcx);",
        "rt_api_tls_get_value" => "c->rax = rt_win_tls_get((uint32_t)c->rcx);",
        "rt_api_tls_set_value" => "c->rax = rt_win_tls_set((uint32_t)c->rcx, c->rdx);",
        "rt_api_exit_thread" => "rt_win_exit_thread((uint32_t)c->rcx);",
        // FreeLibraryAndExitThread(module, code): the statically linked module stays loaded.
        "rt_api_free_library_and_exit_thread" => "rt_win_exit_thread((uint32_t)c->rdx);",

        // --- Locale & Strings ---
        "rt_api_get_cp_info" => {
            "c->rax = rt_win_get_cp_info((uint32_t)c->rcx, (void*)(uintptr_t)c->rdx);"
        }
        "rt_api_get_string_type_w" => {
            "c->rax = rt_win_get_string_type_w((uint32_t)c->rcx, (const uint16_t*)(uintptr_t)c->rdx, (int32_t)(uint32_t)c->r8, (uint16_t*)(uintptr_t)c->r9);"
        }
        "rt_api_compare_string_w" => {
            "c->rax = rt_win_compare_string_w((uint32_t)c->rdx, (const uint16_t*)(uintptr_t)c->r8, (int32_t)(uint32_t)c->r9, (const uint16_t*)(uintptr_t)rd64(c->rsp + 0x20), (int32_t)(uint32_t)rd64(c->rsp + 0x28));"
        }
        "rt_api_lc_map_string_w" => {
            "c->rax = rt_win_lc_map_string_w((uint32_t)c->rdx, (const uint16_t*)(uintptr_t)c->r8, (int32_t)(uint32_t)c->r9, (uint16_t*)(uintptr_t)rd64(c->rsp + 0x20), (int32_t)(uint32_t)rd64(c->rsp + 0x28));"
        }

        // --- Dynamic loader ---
        "rt_api_load_library_a" => {
            "c->rax = rt_win_load_library_a((const char*)(uintptr_t)c->rcx);"
        }
        "rt_api_load_library_w" => {
            "c->rax = rt_win_load_library_w((const uint16_t*)(uintptr_t)c->rcx);"
        }
        "rt_api_get_proc_address" => {
            "c->rax = rt_win_get_proc_address(c->rcx, (const char*)(uintptr_t)c->rdx);"
        }

        // --- GUI alerts ---
        "rt_api_message_box_a" => {
            "c->rax = (uint64_t)rt_win_message_box_a((const char*)(uintptr_t)c->rdx, (const char*)(uintptr_t)c->r8, (uint32_t)c->r9);"
        }
        "rt_api_message_box_w" => {
            "c->rax = (uint64_t)rt_win_message_box_w((const uint16_t*)(uintptr_t)c->rdx, (const uint16_t*)(uintptr_t)c->r8, (uint32_t)c->r9);"
        }

        // --- Registry ---
        "rt_api_reg_create_key_ex_a" => {
            "c->rax = rt_win_reg_create_key_a(c->rcx, (const char*)(uintptr_t)c->rdx, (uint32_t)rd64(c->rsp + 0x28), (uint64_t*)(uintptr_t)rd64(c->rsp + 0x38), (uint32_t*)(uintptr_t)rd64(c->rsp + 0x40));"
        }
        "rt_api_reg_create_key_ex_w" => {
            "c->rax = rt_win_reg_create_key_w(c->rcx, (const uint16_t*)(uintptr_t)c->rdx, (uint32_t)rd64(c->rsp + 0x28), (uint64_t*)(uintptr_t)rd64(c->rsp + 0x38), (uint32_t*)(uintptr_t)rd64(c->rsp + 0x40));"
        }
        "rt_api_reg_open_key_ex_a" => {
            "c->rax = rt_win_reg_open_key_a(c->rcx, (const char*)(uintptr_t)c->rdx, (uint32_t)c->r9, (uint64_t*)(uintptr_t)rd64(c->rsp + 0x20));"
        }
        "rt_api_reg_open_key_ex_w" => {
            "c->rax = rt_win_reg_open_key_w(c->rcx, (const uint16_t*)(uintptr_t)c->rdx, (uint32_t)c->r9, (uint64_t*)(uintptr_t)rd64(c->rsp + 0x20));"
        }
        "rt_api_reg_query_value_ex_a" => {
            "c->rax = rt_win_reg_query_value_a(c->rcx, (const char*)(uintptr_t)c->rdx, (uint32_t*)(uintptr_t)c->r9, (uint8_t*)(uintptr_t)rd64(c->rsp + 0x20), (uint32_t*)(uintptr_t)rd64(c->rsp + 0x28));"
        }
        "rt_api_reg_query_value_ex_w" => {
            "c->rax = rt_win_reg_query_value_w(c->rcx, (const uint16_t*)(uintptr_t)c->rdx, (uint32_t*)(uintptr_t)c->r9, (uint8_t*)(uintptr_t)rd64(c->rsp + 0x20), (uint32_t*)(uintptr_t)rd64(c->rsp + 0x28));"
        }
        "rt_api_reg_set_value_ex_a" => {
            "c->rax = rt_win_reg_set_value_a(c->rcx, (const char*)(uintptr_t)c->rdx, (uint32_t)c->r9, (const uint8_t*)(uintptr_t)rd64(c->rsp + 0x20), (uint32_t)rd64(c->rsp + 0x28));"
        }
        "rt_api_reg_set_value_ex_w" => {
            "c->rax = rt_win_reg_set_value_w(c->rcx, (const uint16_t*)(uintptr_t)c->rdx, (uint32_t)c->r9, (const uint8_t*)(uintptr_t)rd64(c->rsp + 0x20), (uint32_t)rd64(c->rsp + 0x28));"
        }
        "rt_api_reg_delete_value_a" => {
            "c->rax = rt_win_reg_delete_value_a(c->rcx, (const char*)(uintptr_t)c->rdx);"
        }
        "rt_api_reg_delete_value_w" => {
            "c->rax = rt_win_reg_delete_value_w(c->rcx, (const uint16_t*)(uintptr_t)c->rdx);"
        }
        "rt_api_reg_delete_key_a" => {
            "c->rax = rt_win_reg_delete_key_a(c->rcx, (const char*)(uintptr_t)c->rdx);"
        }
        "rt_api_reg_delete_key_w" => {
            "c->rax = rt_win_reg_delete_key_w(c->rcx, (const uint16_t*)(uintptr_t)c->rdx);"
        }
        "rt_api_reg_close_key" => "c->rax = rt_win_reg_close_key(c->rcx);",

        // --- C Runtime ---
        "rt_api_crt_malloc" => "c->rax = (uint64_t)(uintptr_t)malloc((size_t)c->rcx);",
        "rt_api_crt_calloc" => {
            "c->rax = (uint64_t)(uintptr_t)calloc((size_t)c->rcx, (size_t)c->rdx);"
        }
        "rt_api_crt_realloc" => {
            "c->rax = (uint64_t)(uintptr_t)realloc((void*)(uintptr_t)c->rcx, (size_t)c->rdx);"
        }
        "rt_api_crt_free" => "free((void*)(uintptr_t)c->rcx);",
        "rt_api_crt_memcpy" => {
            "c->rax = (uint64_t)(uintptr_t)memcpy((void*)(uintptr_t)c->rcx, (const void*)(uintptr_t)c->rdx, (size_t)c->r8);"
        }
        "rt_api_crt_memmove" => {
            "c->rax = (uint64_t)(uintptr_t)memmove((void*)(uintptr_t)c->rcx, (const void*)(uintptr_t)c->rdx, (size_t)c->r8);"
        }
        "rt_api_crt_memset" => {
            "c->rax = (uint64_t)(uintptr_t)memset((void*)(uintptr_t)c->rcx, (int)(uint8_t)c->rdx, (size_t)c->r8);"
        }
        "rt_api_crt_memcmp" => {
            "c->rax = (uint64_t)(int64_t)memcmp((const void*)(uintptr_t)c->rcx, (const void*)(uintptr_t)c->rdx, (size_t)c->r8);"
        }
        "rt_api_crt_strlen" => "c->rax = (uint64_t)strlen((const char*)(uintptr_t)c->rcx);",
        "rt_api_crt_strcmp" => {
            "c->rax = (uint64_t)(int64_t)strcmp((const char*)(uintptr_t)c->rcx, (const char*)(uintptr_t)c->rdx);"
        }
        "rt_api_crt_strncmp" => {
            "c->rax = (uint64_t)(int64_t)strncmp((const char*)(uintptr_t)c->rcx, (const char*)(uintptr_t)c->rdx, (size_t)c->r8);"
        }
        "rt_api_crt_strcpy" => {
            "c->rax = (uint64_t)(uintptr_t)strcpy((char*)(uintptr_t)c->rcx, (const char*)(uintptr_t)c->rdx);"
        }
        "rt_api_crt_puts" => "c->rax = (uint64_t)(int64_t)puts((const char*)(uintptr_t)c->rcx);",
        "rt_api_crt_putchar" => "c->rax = (uint64_t)(int64_t)putchar((int)c->rcx);",
        "rt_api_crt_atoi" => "c->rax = (uint64_t)(int64_t)atoi((const char*)(uintptr_t)c->rcx);",
        // With the CRT glue, abort() calls the guest's SIGABRT handler and exits with code 3.
        "rt_api_crt_abort" => {
            "\n#ifdef RT_CRT_GLUE\n    rt_crt_abort(c);\n#else\n    abort();\n#endif"
        }
        _ => "rt_trap(\"missing lowering implementation\");",
    };
    writeln!(
        out,
        "void {sym}(CpuState *c) {{\n    (void)c;\n    {body}\n}}\n"
    )
    .unwrap();
}
