# Control inalámbrico y audio en Xbox 360

`xadapter/` contiene el controlador nativo para el Adaptador inalámbrico Xbox de Microsoft, con los cambios que capturan el audio del juego y lo envían a los audífonos conectados al mando. `wireless-input360/` contiene el plugin WirelessInput360 y el cliente ControllerTo360 para enviar los controles desde Windows por red.

## Compilaciones

| Archivo en `dist/` | Uso |
| --- | --- |
| `xadapter/recovery-diagnostics/Apps/xadapter/xa.xex` | Compilación actual con recuperación del adaptador, prioridad de control sobre audio y diagnósticos ampliados. |
| `xadapter/reconnect-audio/Apps/xadapter/xa.xex` | Compilación anterior con reconexión, emparejamiento automático cuando el adaptador está libre y conexión en caliente de audífonos. |
| `xadapter/fast/Apps/xadapter/xa.xex` | Compilación original de control inalámbrico que se cargaba desde la USB. Su código está en `usb-baseline`. |
| `xadapter/audio/Apps/xadapter/xa.xex` | Primera compilación experimental con audio estéreo de 48 kHz. Se archivó desde `xa.audio-20261125.bak.xex`. |
| `wireless-input360/baseline/WirelessInput360/WirelessInput360.xex` | Plugin de control por red conservado en la USB. Su código está en `usb-baseline`. |
| `wireless-input360/guide-safe/WirelessInput360/WirelessInput360.GuideSafe.xex` | Variante del plugin de control por red con el ajuste del botón Guía. Su código está en `main`. |

Las cuatro compilaciones históricas coinciden con los originales de la USB. Todas las huellas SHA-256 están en [dist/SHA256SUMS](dist/SHA256SUMS). La compilación actual pasó las pruebas de reconexión y detección de audífonos en el PC. Queda pendiente verificarla con el mando y los audífonos en la consola.

## Reconexión y audífonos

- Si el mando se apaga, el controlador libera su sesión al recibir el aviso de apagado o después de 15 segundos sin tráfico. Un mando ya emparejado puede asociarse de nuevo al encenderse.
- Al volver de la PC, pon el mando en modo de emparejamiento. Cuando el adaptador no tiene otros mandos conectados sigue anunciándose en su canal después de la ventana inicial. Con otro mando conectado, el botón del adaptador abre la ventana de emparejamiento.
- El audio de los audífonos se activa al conectar el cable al mando y completar la negociación. Al desconectar el cable o apagar el mando, el plugin deja de capturar el audio de la consola.

## Recuperación y diagnóstico

- Ante un fallo USB persistente, el plugin intenta volver a enumerar el adaptador. Espera a que terminen o se cancelen todas las transferencias antes de reiniciarlo. Si el sistema sigue reteniendo una transferencia, deja el adaptador en espera hasta que lo reconectes físicamente.
- El control y el audio usan colas separadas. Se atienden primero los mensajes del mando y los paquetes de audio que llevan 32 ms en espera se descartan.
- En PowerShell, define `$env:XBOX` con la dirección de la consola y ejecuta `python xadapter/xbox360/xa.py status` desde la raíz del proyecto. Muestra los audífonos detectados, el estado de la captura, la señal, los envíos USB, los descartes y el resultado de recuperación. `watch` muestra cambios de estado en directo. La compilación empaquetada incluye la dirección de diagnóstico y puede consultarse sin compilar en Windows.

## Compilar

- **xadapter**. Ejecuta `OXC=/ruta/al/sysroot bash build.sh` desde `xadapter/xbox360`. Requiere OpenXeChain y `synthxex-patched`. El binario queda en `xadapter/xbox360/out/xa.xex`. [Guía de desarrollo](xadapter/docs/DEVELOPMENT.md)
- **WirelessInput360**. Ejecuta `powershell -File wireless-input360/build-plugin.ps1 -XdkRoot 'C:\ruta\a\21256.3'`. El directorio debe contener `XDK` y los targets de MSBuild para Xbox 360. La compilación queda en `build/WirelessInput360/`.
- **ControllerTo360**. Abre `wireless-input360/Windows/ControllerTo360.sln` en Visual Studio y compila `Release | x64`. Coloca `SDL3.dll` de `wireless-input360/Windows/lib/x64/` junto al ejecutable. [Instrucciones de WirelessInput360](wireless-input360/README.md)

El firmware del adaptador se obtiene desde Microsoft con `xadapter/get-firmware.ps1`. Para configurar WirelessInput360, usa [WirelessInput360.ini.example](wireless-input360/WirelessInput360.ini.example) y pon la dirección IPv4 del PC.

## Origen

- WirelessInput360 deriva de [UncreativeXenon/WirelessInput360](https://github.com/UncreativeXenon/WirelessInput360) en `105f2b1` y conserva su [licencia MIT](wireless-input360/LICENSE).
- xadapter deriva de [Jacckii/Xbox360-Series-Controllers-Native](https://github.com/Jacckii/Xbox360-Series-Controllers-Native) en `fe25bc8`. Se conservan su [licencia GPL](xadapter/LICENSE) y la [licencia de micro-ecc](xadapter/third_party/micro-ecc/LICENSE.txt). `usb-baseline` conserva los cambios de la compilación sin audio y `main` añade los cambios locales para audífonos.
