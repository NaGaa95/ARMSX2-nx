#pragma once
#include <cstddef>
#include <string>

// The Switch's HOME Menu forwarder for this launcher (the Switch 2 has none): installs or updates the application
// whose loader (fwd/) starts launcherNro, an existing sdmc:/ NRO, with all four CPU cores.
bool forwarder_create_launcher(const std::string &launcherNro,char *err,std::size_t errSize);
