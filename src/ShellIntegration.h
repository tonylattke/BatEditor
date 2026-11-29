#pragma once

#include <QString>

// Integración con el Explorador de Windows (solo para el usuario actual, sin
// permisos de administrador): «Abrir con BatCode» en el menú contextual de
// archivos y carpetas, y BatCode en la lista «Abrir con». En otros sistemas
// no hace nada.
namespace ShellIntegration {

bool isSupported();                 // true solo en Windows
bool isRegistered();                // las entradas existen y apuntan a este ejecutable
bool setRegistered(bool registered, QString *error = nullptr);
// Si ya estaba registrado con otra ruta del ejecutable (se movió la carpeta), la actualiza
void refreshIfRegistered();

} // namespace ShellIntegration
