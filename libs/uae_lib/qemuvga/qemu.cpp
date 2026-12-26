#include "sysconfig.h"
#include "sysdeps.h"

#include "uae/dlopen.h"
#include "uae/ppc.h"
#include "uae/qemu.h"

UAE_DEFINE_IMPORT_FUNCTION(qemu_uae_version)
UAE_DEFINE_IMPORT_FUNCTION(qemu_uae_init)
UAE_DEFINE_IMPORT_FUNCTION(qemu_uae_start)

UAE_DEFINE_IMPORT_FUNCTION(qemu_uae_slirp_init)
UAE_DEFINE_IMPORT_FUNCTION(qemu_uae_slirp_input)

UAE_DEFINE_IMPORT_FUNCTION(qemu_uae_ppc_init)
UAE_DEFINE_IMPORT_FUNCTION(qemu_uae_ppc_in_cpu_thread)

static bool init_ppc(UAE_DLHANDLE handle)
{
	UAE_IMPORT_FUNCTION(handle, qemu_uae_ppc_init);
	UAE_IMPORT_FUNCTION(handle, qemu_uae_ppc_in_cpu_thread);

	if (qemu_uae_ppc_init) {
		const TCHAR *model;
		uint32_t hid1;
		uae_ppc_get_model(&model, &hid1);
		char *model_s = ua(model);
		bool ok = qemu_uae_ppc_init(model_s, hid1);
		free(model_s);
		if (!ok) {
			write_log(_T("PPC: The qemu-uae library rejected the CPU model %s\n"), model);
			return false;
		}
	}
	return true;
}

#ifdef WITH_QEMU_SLIRP
static void init_slirp(UAE_DLHANDLE handle)
{
	UAE_IMPORT_FUNCTION(handle, qemu_uae_slirp_init);
	UAE_IMPORT_FUNCTION(handle, qemu_uae_slirp_input);
	UAE_EXPORT_FUNCTION(handle, uae_slirp_output);

	if (qemu_uae_slirp_init) {
		qemu_uae_slirp_init();
	}
}
#endif

UAE_DLHANDLE uae_qemu_uae_init(void)
{
	static bool initialized;
	static UAE_DLHANDLE handle;
	if (initialized) {
		return handle;
	}
	initialized = true;

	handle = uae_dlopen_plugin(_T("qemu-uae"));
	if (!handle) {
		write_log(_T("PPC: Cannot load the qemu-uae library, the PowerPC of the board will not run\n"));
		gui_message(_T("Error loading qemu-uae plugin: the PowerPC of the board will not run.\n"
			"The library belongs next to the executable, or set QUAESAR_PLUGIN_DIR.\n"));
		return handle;
	}
	write_log(_T("Loaded qemu-uae library at %p\n"), handle);

	/* Check major version (=) and minor version (>=) */

	qemu_uae_version = (qemu_uae_version_function) uae_dlsym(
		handle, "qemu_uae_version");

	int major = 0, minor = 0, revision = 0;
	if (qemu_uae_version) {
		qemu_uae_version(&major, &minor, &revision);
	}
	if (major != QEMU_UAE_VERSION_MAJOR) {
		gui_message(
			_T("PPC: Wanted qemu-uae version %d.x (got %d.x)\n"),
			QEMU_UAE_VERSION_MAJOR, major);
		handle = NULL;
		return handle;
	}
	if (minor < QEMU_UAE_VERSION_MINOR) {
		gui_message(
			_T("PPC: Wanted qemu-uae version >= %d.%d (got %d.%d)\n"),
			QEMU_UAE_VERSION_MAJOR, QEMU_UAE_VERSION_MINOR,
			major, minor);
		handle = NULL;
		return handle;
	}

	/* ppc.cpp calls these without further checks */
	static const char *const required[] = {
		"qemu_uae_ppc_init", "qemu_uae_ppc_in_cpu_thread", "qemu_uae_ppc_external_interrupt", "qemu_uae_lock",
		"ppc_cpu_map_memory", "ppc_cpu_run_continuous", "ppc_cpu_set_state", "ppc_cpu_reset",
	};
	for (const char *name : required) {
		if (!uae_dlsym(handle, name)) {
			gui_message(_T("PPC: %s not found in the qemu-uae library\n"), name);
			handle = NULL;
			return handle;
		}
	}

	/* Retrieve function pointers from library */

	UAE_IMPORT_FUNCTION(handle, qemu_uae_init);
	UAE_IMPORT_FUNCTION(handle, qemu_uae_start);

	if (qemu_uae_init) {
		qemu_uae_init();
	} else {
		gui_message(_T("qemu_uae_init not found"));
		handle = NULL;
		return handle;
	}

	if (!init_ppc(handle)) {
		gui_message(_T("PPC: Cannot initialize the PowerPC CPU, check ppc_model\n"));
		handle = NULL;
		return handle;
	}
#ifdef WITH_QEMU_SLIRP
	init_slirp(handle);
#endif

	if (qemu_uae_start) {
		qemu_uae_start();
	} else {
		gui_message(_T("qemu_uae_start not found"));
		handle = NULL;
		return handle;
	}

	return handle;
}
