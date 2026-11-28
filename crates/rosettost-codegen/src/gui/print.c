/* ============================ winspool.drv: a system without printers ============================
   The glue connects no printers, as PrintDlg already says (PDERR_NODEFAULTPRN in comdlg.c), and
   the spooler agrees: EnumPrinters lists none, there is no default printer, opening one fails
   with ERROR_INVALID_PRINTER_NAME, and no printer handle or print job DC can exist.
   shortcut: printing isn't connected to the Mac's print system; route it through
   NSPrintOperation when an app has to print. */

#define RT_ERROR_INVALID_PRINTER_NAME 1801u

/* GetDefaultPrinterW(LPWSTR buffer, LPDWORD cch) */
RT_GUI_API(rt_api_get_default_printer_w) {
    g_last_error = GP(1) ? 2u : 87u; /* ERROR_FILE_NOT_FOUND: no default printer */
    GRET(0);
}
/* EnumPrintersW(flags, name, level, buffer, cb, pcbNeeded, pcReturned) */
RT_GUI_API(rt_api_enum_printers_w) {
    uint32_t level = GU(2);
    uint8_t *needed = (uint8_t *)GP(5), *returned = (uint8_t *)GP(6);
    if (!needed || !returned) { g_last_error = 1784; GRET(0); return; } /* ERROR_INVALID_USER_BUFFER */
    if (level != 1 && level != 2 && level != 4 && level != 5) { g_last_error = 124; GRET(0); return; } /* ERROR_INVALID_LEVEL */
    uint32_t zero = 0;
    memcpy(needed, &zero, 4); memcpy(returned, &zero, 4);
    GRET(1);
}
/* OpenPrinterW(name, HANDLE *printer, defaults) */
RT_GUI_API(rt_api_open_printer_w) {
    if (GP(1)) { uint64_t z = 0; memcpy(GP(1), &z, 8); }
    g_last_error = RT_ERROR_INVALID_PRINTER_NAME;
    GRET(0);
}
RT_GUI_API(rt_api_close_printer) { g_last_error = 6; GRET(0); }
RT_GUI_API(rt_api_get_printer_w) { g_last_error = 6; GRET(0); }
/* DocumentPropertiesW(hwnd, printer, name, devmode out, devmode in, mode): a negative LONG on failure */
RT_GUI_API(rt_api_document_properties_w) { g_last_error = RT_ERROR_INVALID_PRINTER_NAME; GRETI(-1); }
/* DeviceCapabilitiesW(device, port, capability, output, devmode): -1 on failure */
RT_GUI_API(rt_api_device_capabilities_w) { g_last_error = RT_ERROR_INVALID_PRINTER_NAME; GRETI(-1); }
/* AbortDoc(hdc): SP_ERROR, as no DC has a print job */
RT_GUI_API(rt_api_abort_doc) { g_last_error = 6; GRETI(-1); }
