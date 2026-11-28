use std::fmt::Write as _;

pub fn emit_known_api_fn(out: &mut String, sym: &str) {
    if crate::crt_glue::emit_crt_api_fn(out, sym) {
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
        "rt_api_terminate_process" => {
            "if (c->rcx == ~0ULL) { rt_run_exit_hook(); _exit((int)(uint32_t)c->rdx); } g_last_error = 6; c->rax = 0;"
        }
        "rt_api_sleep" => "rt_win_sleep((uint32_t)c->rcx);",
        "rt_api_get_tick_count" => "c->rax = (uint32_t)(rt_monotonic_ns() / 1000000ULL);",
        "rt_api_get_tick_count64" => "c->rax = rt_monotonic_ns() / 1000000ULL;",
        "rt_api_get_current_process_id" => "c->rax = (uint64_t)(uint32_t)getpid();",
        "rt_api_get_current_thread_id" => "c->rax = rt_thread_id();",
        "rt_api_get_current_process" => "c->rax = ~0ULL;",
        "rt_api_get_current_thread" => "c->rax = (uint64_t)-2LL;",
        "rt_api_get_last_error" => "c->rax = (uint64_t)g_last_error;",
        "rt_api_set_last_error" => "g_last_error = (uint32_t)c->rcx;",
        "rt_api_return_zero" => "c->rax = 0;",
        "rt_api_return_one" => "c->rax = 1;",
        "rt_api_is_processor_feature_present" => {
            "\n#ifdef RT_ARCH_ARM64\n    c->rax = rt_a64_processor_feature((uint32_t)c->rcx);\n#else\n    uint32_t f = (uint32_t)c->rcx; c->rax = (f == 6 || f == 10 || f == 17) ? 1ULL : 0ULL;\n#endif"
        }
        "rt_api_encode_pointer" => "c->rax = c->rcx;",
        "rt_api_raise_exception" => "rt_trap(\"guest called RaiseException\");",
        "rt_api_output_debug_a" => "if (c->rcx) fputs((const char*)(uintptr_t)c->rcx, stderr);",
        "rt_api_output_debug_w" => {
            "char _b[1024]; if (c->rcx && rt_utf16_to_utf8((const uint16_t*)(uintptr_t)c->rcx, _b, sizeof(_b))) fputs(_b, stderr);"
        }
        "rt_api_get_utf8_cp" => "c->rax = 65001ULL;",
        "rt_api_get_default_lcid" => "c->rax = 0x0409ULL;",
        "rt_api_get_drive_type" => "c->rax = 3ULL;", /* DRIVE_FIXED */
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
        "rt_api_create_file_a" => {
            "c->rax = rt_win_create_file_a((const char*)(uintptr_t)c->rcx, (uint32_t)c->rdx, (uint32_t)c->r8, (uint32_t)rd64(c->rsp + 0x20));"
        }
        "rt_api_create_file_w" => {
            "c->rax = rt_win_create_file_w((const uint16_t*)(uintptr_t)c->rcx, (uint32_t)c->rdx, (uint32_t)c->r8, (uint32_t)rd64(c->rsp + 0x20));"
        }
        "rt_api_close_handle" => "c->rax = rt_win_close_handle(c->rcx);",
        "rt_api_duplicate_handle" => {
            "c->rax = rt_win_duplicate_handle(c->rdx, (uint64_t*)(uintptr_t)c->r9);"
        }
        "rt_api_create_pipe" => {
            "c->rax = rt_win_create_pipe((uint64_t*)(uintptr_t)c->rcx, (uint64_t*)(uintptr_t)c->rdx);"
        }
        "rt_api_peek_named_pipe" => {
            "c->rax = rt_win_peek_named_pipe(c->rcx, (void*)(uintptr_t)c->rdx, (uint32_t)c->r8, (uint32_t*)(uintptr_t)rd64(c->rsp + 0x20));"
        }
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
        "rt_api_get_file_attributes_w" => {
            "c->rax = rt_win_get_file_attributes_w((const uint16_t*)(uintptr_t)c->rcx);"
        }
        "rt_api_get_file_attributes_ex_w" => {
            "c->rax = rt_win_get_file_attributes_ex_w((const uint16_t*)(uintptr_t)c->rcx, (void*)(uintptr_t)c->r8);"
        }
        "rt_api_get_file_info_by_handle" => {
            "c->rax = rt_win_get_file_info_by_handle(c->rcx, (void*)(uintptr_t)c->rdx);"
        }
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
        "rt_api_find_first_file_w" => {
            "c->rax = rt_win_find_first_file_w((const uint16_t*)(uintptr_t)c->rcx, (void*)(uintptr_t)c->rdx);"
        }
        "rt_api_find_first_file_ex_w" => {
            "c->rax = rt_win_find_first_file_w((const uint16_t*)(uintptr_t)c->rcx, (void*)(uintptr_t)c->r8);"
        }
        "rt_api_find_next_file_w" => {
            "c->rax = rt_win_find_next_file_w(c->rcx, (void*)(uintptr_t)c->rdx);"
        }
        "rt_api_find_close" => "c->rax = rt_win_find_close(c->rcx);",

        // --- File Mapping ---
        "rt_api_create_file_mapping_w" => {
            "c->rax = rt_win_create_file_mapping(c->rcx, (uint32_t)c->r8, (uint32_t)c->r9, (uint32_t)rd64(c->rsp + 0x20));"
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
        "rt_api_local_free" => "free((void*)(uintptr_t)c->rcx); c->rax = 0;",
        "rt_api_virtual_alloc" => {
            "c->rax = rt_win_virtual_alloc((void*)(uintptr_t)c->rcx, (size_t)c->rdx, (uint32_t)c->r8);"
        }
        "rt_api_virtual_free" => {
            "c->rax = rt_win_virtual_free((void*)(uintptr_t)c->rcx, (size_t)c->rdx, (uint32_t)c->r8);"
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
        "rt_api_set_environment_variable_w" => {
            "c->rax = rt_win_set_env_w((const uint16_t*)(uintptr_t)c->rcx, (const uint16_t*)(uintptr_t)c->rdx);"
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
        "rt_api_create_process_w" => "g_last_error = 50; c->rax = 0;", /* ERROR_NOT_SUPPORTED */
        "rt_api_get_exit_code_process" => "if (c->rdx) wr32(c->rdx, 0); c->rax = 1;",

        // --- Sync & Threading ---
        "rt_api_init_critical_section" => "rt_win_init_cs((void*)(uintptr_t)c->rcx); c->rax = 1;",
        "rt_api_enter_critical_section" => "rt_win_enter_cs((void*)(uintptr_t)c->rcx);",
        "rt_api_try_enter_critical_section" => {
            "c->rax = rt_win_try_enter_cs((void*)(uintptr_t)c->rcx);"
        }
        "rt_api_leave_critical_section" => "rt_win_leave_cs((void*)(uintptr_t)c->rcx);",
        "rt_api_delete_critical_section" => "rt_win_delete_cs((void*)(uintptr_t)c->rcx);",
        "rt_api_init_srw_lock" => "if (c->rcx) wr64(c->rcx, 0);",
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
        "rt_api_create_thread" => {
            "c->rax = rt_win_create_thread(c->r8, c->r9, (uint32_t*)(uintptr_t)rd64(c->rsp + 0x28));"
        }
        "rt_api_exit_thread" => "rt_win_exit_thread((uint32_t)c->rcx);",
        "rt_api_wait_for_single_object" => "c->rax = rt_win_wait_single(c->rcx, (uint32_t)c->rdx);",

        // --- Locale & Strings ---
        "rt_api_mb_to_wc" => {
            "c->rax = rt_win_mb_to_wc((uint32_t)c->rcx, (const char*)(uintptr_t)c->r8, (int32_t)(uint32_t)c->r9, (uint16_t*)(uintptr_t)rd64(c->rsp + 0x20), (int32_t)(uint32_t)rd64(c->rsp + 0x28));"
        }
        "rt_api_wc_to_mb" => {
            "c->rax = rt_win_wc_to_mb((uint32_t)c->rcx, (const uint16_t*)(uintptr_t)c->r8, (int32_t)(uint32_t)c->r9, (char*)(uintptr_t)rd64(c->rsp + 0x20), (int32_t)(uint32_t)rd64(c->rsp + 0x28));"
        }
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
        "rt_api_get_locale_info_w" => {
            "c->rax = rt_win_get_locale_info_w((uint32_t)c->rdx, (uint16_t*)(uintptr_t)c->r8, (int32_t)(uint32_t)c->r9);"
        }
        "rt_api_get_date_format_w" => "c->rax = 0;",
        "rt_api_get_time_format_w" => "c->rax = 0;",
        "rt_api_format_message_w" => {
            "c->rax = rt_win_format_message_w((uint32_t)c->rcx, (uint32_t)c->r8, (uint16_t*)(uintptr_t)rd64(c->rsp + 0x20), (uint32_t)rd64(c->rsp + 0x28));"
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

        // --- Win32 GUI Windowing & Controls (AppKit / CoreGraphics) ---
        "rt_api_register_class_ex_a" => {
            "c->rax = rt_win_register_class_ex_a((const uint8_t*)(uintptr_t)c->rcx);"
        }
        "rt_api_register_class_ex_w" => {
            "c->rax = rt_win_register_class_ex_w((const uint8_t*)(uintptr_t)c->rcx);"
        }
        "rt_api_register_class_a" => {
            "c->rax = rt_win_register_class_a((const uint8_t*)(uintptr_t)c->rcx);"
        }
        "rt_api_register_class_w" => {
            "c->rax = rt_win_register_class_w((const uint8_t*)(uintptr_t)c->rcx);"
        }
        "rt_api_create_window_ex_a" => {
            "c->rax = rt_win_create_window_ex_a((uint32_t)c->rcx, c->rdx, (const char*)(uintptr_t)c->r8, (uint32_t)c->r9, (int32_t)rd64(c->rsp + 0x20), (int32_t)rd64(c->rsp + 0x28), (int32_t)rd64(c->rsp + 0x30), (int32_t)rd64(c->rsp + 0x38), rd64(c->rsp + 0x40), rd64(c->rsp + 0x48), rd64(c->rsp + 0x50), rd64(c->rsp + 0x58));"
        }
        "rt_api_create_window_ex_w" => {
            "c->rax = rt_win_create_window_ex_w((uint32_t)c->rcx, c->rdx, (const uint16_t*)(uintptr_t)c->r8, (uint32_t)c->r9, (int32_t)rd64(c->rsp + 0x20), (int32_t)rd64(c->rsp + 0x28), (int32_t)rd64(c->rsp + 0x30), (int32_t)rd64(c->rsp + 0x38), rd64(c->rsp + 0x40), rd64(c->rsp + 0x48), rd64(c->rsp + 0x50), rd64(c->rsp + 0x58));"
        }
        "rt_api_show_window" => "c->rax = rt_win_show_window(c->rcx, (int32_t)c->rdx);",
        "rt_api_update_window" => "c->rax = rt_win_update_window(c->rcx);",
        "rt_api_destroy_window" => "c->rax = rt_win_destroy_window(c->rcx);",
        "rt_api_get_message" => {
            "c->rax = rt_win_get_message((uint8_t*)(uintptr_t)c->rcx, c->rdx, (uint32_t)c->r8, (uint32_t)c->r9);"
        }
        "rt_api_peek_message" => {
            "c->rax = rt_win_peek_message((uint8_t*)(uintptr_t)c->rcx, c->rdx, (uint32_t)c->r8, (uint32_t)c->r9, (uint32_t)rd64(c->rsp + 0x20));"
        }
        "rt_api_translate_message" => "c->rax = 1;",
        "rt_api_dispatch_message" => {
            "c->rax = rt_win_dispatch_message((const uint8_t*)(uintptr_t)c->rcx);"
        }
        "rt_api_def_window_proc" => {
            "c->rax = rt_win_def_window_proc(c->rcx, (uint32_t)c->rdx, c->r8, c->r9);"
        }
        "rt_api_send_message_a" => {
            "c->rax = rt_win_send_message_a(c->rcx, (uint32_t)c->rdx, c->r8, c->r9);"
        }
        "rt_api_send_message_w" => {
            "c->rax = rt_win_send_message_w(c->rcx, (uint32_t)c->rdx, c->r8, c->r9);"
        }
        "rt_api_post_message" => {
            "c->rax = rt_gui_enqueue(c->rcx, (uint32_t)c->rdx, c->r8, c->r9) ? 1ULL : 0ULL;"
        }
        "rt_api_post_quit_message" => {
            "g_quit_posted = true; g_quit_code = (int)(int32_t)c->rcx; rt_gui_enqueue(0, RT_WM_QUIT, (uint64_t)(uint32_t)c->rcx, 0);"
        }
        "rt_api_set_window_text_a" => {
            "c->rax = rt_win_set_window_text_a(c->rcx, (const char*)(uintptr_t)c->rdx);"
        }
        "rt_api_set_window_text_w" => {
            "c->rax = rt_win_set_window_text_w(c->rcx, (const uint16_t*)(uintptr_t)c->rdx);"
        }
        "rt_api_get_window_text_a" => {
            "c->rax = rt_win_get_window_text_a(c->rcx, (char*)(uintptr_t)c->rdx, (int32_t)c->r8);"
        }
        "rt_api_get_window_text_w" => {
            "c->rax = rt_win_get_window_text_w(c->rcx, (uint16_t*)(uintptr_t)c->rdx, (int32_t)c->r8);"
        }
        "rt_api_get_window_text_len_a" => "c->rax = rt_win_get_window_text_len_a(c->rcx);",
        "rt_api_get_window_text_len_w" => "c->rax = rt_win_get_window_text_len_w(c->rcx);",
        "rt_api_get_client_rect" => {
            "c->rax = rt_win_get_client_rect(c->rcx, (int32_t*)(uintptr_t)c->rdx);"
        }
        "rt_api_get_window_rect" => {
            "c->rax = rt_win_get_window_rect(c->rcx, (int32_t*)(uintptr_t)c->rdx);"
        }
        "rt_api_move_window" => {
            "c->rax = rt_win_move_window(c->rcx, (int32_t)c->rdx, (int32_t)c->r8, (int32_t)c->r9, (int32_t)rd64(c->rsp + 0x20));"
        }
        "rt_api_invalidate_rect" => "c->rax = rt_win_invalidate_rect(c->rcx);",
        "rt_api_get_dlg_item" => "c->rax = rt_win_get_dlg_item(c->rcx, (int32_t)c->rdx);",
        "rt_api_enable_window" => "c->rax = rt_win_enable_window(c->rcx, (int32_t)c->rdx);",
        "rt_api_set_focus" => "c->rax = rt_win_set_focus(c->rcx);",
        "rt_api_begin_paint" => "c->rax = rt_win_begin_paint(c->rcx, (uint8_t*)(uintptr_t)c->rdx);",
        "rt_api_end_paint" => "c->rax = rt_win_end_paint(c->rcx);",
        "rt_api_fill_rect" => {
            "c->rax = rt_win_fill_rect(c->rcx, (const int32_t*)(uintptr_t)c->rdx, c->r8);"
        }
        "rt_api_draw_text_a" => {
            "c->rax = rt_win_draw_text_a(c->rcx, (const char*)(uintptr_t)c->rdx, (int32_t)c->r8, (int32_t*)(uintptr_t)c->r9, (uint32_t)rd64(c->rsp + 0x20));"
        }
        "rt_api_draw_text_w" => {
            "c->rax = rt_win_draw_text_w(c->rcx, (const uint16_t*)(uintptr_t)c->rdx, (int32_t)c->r8, (int32_t*)(uintptr_t)c->r9, (uint32_t)rd64(c->rsp + 0x20));"
        }
        "rt_api_create_menu" => "c->rax = rt_win_create_menu(false);",
        "rt_api_create_popup_menu" => "c->rax = rt_win_create_menu(true);",
        "rt_api_append_menu_a" => {
            "c->rax = rt_win_append_menu_a(c->rcx, (uint32_t)c->rdx, c->r8, (const char*)(uintptr_t)c->r9);"
        }
        "rt_api_append_menu_w" => {
            "c->rax = rt_win_append_menu_w(c->rcx, (uint32_t)c->rdx, c->r8, (const uint16_t*)(uintptr_t)c->r9);"
        }
        "rt_api_set_menu" => "c->rax = rt_win_set_menu(c->rcx, c->rdx);",
        "rt_api_set_timer" => "c->rax = rt_win_set_timer(c->rcx, c->rdx, (uint32_t)c->r8, c->r9);",
        "rt_api_kill_timer" => "c->rax = rt_win_kill_timer(c->rcx, c->rdx);",

        // --- GDI Drawing (CoreGraphics) ---
        "rt_api_get_stock_object" => "c->rax = rt_win_get_stock_object((int32_t)c->rcx);",
        "rt_api_create_solid_brush" => "c->rax = rt_win_alloc_gdi(1, (uint32_t)c->rcx, 1);",
        "rt_api_create_pen" => {
            "c->rax = rt_win_alloc_gdi(2, (uint32_t)c->r8, (int)(int32_t)c->rdx);"
        }
        "rt_api_select_object" => {
            "RtPaintDc *_dc = (RtPaintDc*)(uintptr_t)c->rcx; RtGdiObj *_o = rt_win_get_gdi(c->rdx); uint64_t _prev = 0; if (_dc && _o) { if (_o->kind == 1) { _prev = _dc->cur_brush; _dc->cur_brush = c->rdx; } else if (_o->kind == 2) { _prev = _dc->cur_pen; _dc->cur_pen = c->rdx; } } c->rax = _prev;"
        }
        "rt_api_delete_object" => "c->rax = rt_win_delete_gdi(c->rcx);",
        "rt_api_set_text_color" => {
            "RtPaintDc *_dc = (RtPaintDc*)(uintptr_t)c->rcx; uint32_t _old = _dc ? _dc->text_color : 0; if (_dc) _dc->text_color = (uint32_t)c->rdx; c->rax = _old;"
        }
        "rt_api_set_bk_color" => {
            "RtPaintDc *_dc = (RtPaintDc*)(uintptr_t)c->rcx; uint32_t _old = _dc ? _dc->bk_color : 0; if (_dc) _dc->bk_color = (uint32_t)c->rdx; c->rax = _old;"
        }
        "rt_api_set_bk_mode" => {
            "RtPaintDc *_dc = (RtPaintDc*)(uintptr_t)c->rcx; int _old = _dc ? _dc->bk_mode : 0; if (_dc) _dc->bk_mode = (int)(int32_t)c->rdx; c->rax = (uint64_t)(uint32_t)_old;"
        }
        "rt_api_text_out_a" => {
            "c->rax = rt_win_text_out_a(c->rcx, (int32_t)c->rdx, (int32_t)c->r8, (const char*)(uintptr_t)c->r9, (int32_t)rd64(c->rsp + 0x20));"
        }
        "rt_api_text_out_w" => {
            "c->rax = rt_win_text_out_w(c->rcx, (int32_t)c->rdx, (int32_t)c->r8, (const uint16_t*)(uintptr_t)c->r9, (int32_t)rd64(c->rsp + 0x20));"
        }
        "rt_api_rectangle" => {
            "c->rax = rt_win_rectangle(c->rcx, (int32_t)c->rdx, (int32_t)c->r8, (int32_t)c->r9, (int32_t)rd64(c->rsp + 0x20));"
        }
        "rt_api_move_to_ex" => {
            "RtPaintDc *_dc = (RtPaintDc*)(uintptr_t)c->rcx; if (_dc) { if (c->r9) { int32_t _p[2] = { _dc->pen_x, _dc->pen_y }; memcpy((void*)(uintptr_t)c->r9, _p, 8); } _dc->pen_x = (int32_t)c->rdx; _dc->pen_y = (int32_t)c->r8; c->rax = 1; } else { c->rax = 0; }"
        }
        "rt_api_line_to" => "c->rax = rt_win_line_to(c->rcx, (int32_t)c->rdx, (int32_t)c->r8);",

        // --- Windows Registry (CFPreferences plist) ---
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
