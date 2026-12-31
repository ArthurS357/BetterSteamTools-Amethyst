<div align="center">
  <img src="docs/bst.png" width="100%" alt="Logo de AmethystTool">

  <h1>AmethystTool - a fork of OpenSteamTools!</h1>

  <p>
    <strong>Herramienta de código abierto para desbloquear Steam</strong>
  </p>

  <p>
    <img src="https://img.shields.io/badge/C%2B%2B-20%2B-2ea44f?logo=cplusplus&logoColor=white" alt="C++ 20+">
    <img src="https://img.shields.io/badge/CMake-3.20%2B-2ea44f?logo=cmake&logoColor=white" alt="CMake 3.20+">
    <img src="https://img.shields.io/badge/Windows-only-d73a49?logo=windows&logoColor=white" alt="Solo Windows">
    <a href="https://deepwiki.com/OpenSteam001/OpenSteamTool">
      <img src="https://deepwiki.com/badge.svg" alt="Ask DeepWiki">
    </a>
  </p>

  <p>
    <a href="README.md">
      <img src="https://flagcdn.com/w40/us.png" width="22" alt="Bandera de Estados Unidos">
      English
    </a>
    &nbsp;|&nbsp;
    <a href="README_ES.md">
      <img src="https://flagcdn.com/w40/es.png" width="22" alt="Bandera de España">
      Español
    </a>
  </p>
</div>

> **Traducción pendiente.** Este README en español puede no reflejar las novedades de la v1.5.0 (failover de manifiestos, `version_pin`, grabador de huellas, `pattern_migrate`). La referencia vigente es el [README.md en inglés](README.md); el [CHANGELOG](CHANGELOG.md) detalla los cambios.

## Acerca de este fork (Amethyst)

AmethystTool es un fork de OpenSteamTools reforzado en privacidad. Diferencias de comportamiento respecto al upstream:

- **No hay autoactualización.** El upstream descargaba una DLL de reemplazo al inicio y se sobrescribía a sí mismo, verificando la integridad solo contra un hash servido por el mismo canal — de modo que quien controlara un espejo controlaba el código que se ejecutaba en tu máquina (un vector de ejecución remota de código), y el fork quedaba atado a la infraestructura del upstream. La compilación de Amethyst eliminó ese código en la v1.8.3; una tabla `[update]` en `amethysttool.toml` se ignora.
- **La telemetría está desactivada por defecto.** La API de estadísticas (`https://stats.opensteamtool.com/{appid}`, que revela qué aplicaciones lanzas) es opcional: `[stats] enable_api = false` salvo que la actives.
- **Caché local resiliente.** La [búsqueda de patrones](#compatibilidad-con-versiones-de-steam) lee primero una caché local bajo `<Steam>\amethysttool\` y solo consulta los rastreadores steam-monitor cuando no hay caché (normalmente tras una actualización de Steam).
- **Superficie renombrada.** La DLL es `AmethystTool.dll` y el archivo de configuración es `amethysttool.toml`. La configuración de un `opensteamtool.toml` previo al renombrado se migra automáticamente en el primer inicio — consulta [Migración de configuración](#migración-de-configuración).

> **Prueba en un entorno aislado antes de usarlo en tu cuenta principal.** Inyectar en Steam conlleva un riesgo para la cuenta que asumes por completo — consulta [TESTING.md](TESTING.md).

## Características

### Desbloqueos principales
- Desbloquea una cantidad ilimitada de juegos que no poseas.
- Desbloquea todos los DLC para juegos que no poseas.
- Soporta la carga automática de claves de descifrado de depósitos(depots) desde la configuración de Lua.
- Soporta la descarga automática de manifiestos a través de las APIs ascendentes (upstream APIs) de `opensteamtool` / `steamrun` / `wudrm` (por defecto es opensteamtool), o mediante un endpoint personalizado de Lua (ver [Manifest a traves de Lua](#manifest-via-lua)).
- Soporta la descarga de juegos protegidos o DLCs que requieran un token de acceso.
- Soporta la vinculación de manifiestos para evitar que juegos específicos se actualicen.

### Recarga rápida
- Añadir, modificar, eliminar o sobrescribir archivos `.lua` en cualquier directorio supervisado activa automáticamente una recarga. No se necesita reiniciar ni alternar entre modo desconectado/conectado.

### Inyección
> **No incluido en las compilaciones por defecto (v1.8.0).** Recompila con `-DOST_ENABLE_INJECT=ON`. CloudRedirect (`[cloud]`) requiere `-DOST_ENABLE_CLOUD_REDIRECT=ON`. Además, los `.lua` se ejecutan aislados (sin `os`, `io`, `package`, `debug`, `load`, `dofile`, `loadfile`).

- Añade inyección opcional de DLL en procesos de juego mediante una o varias entradas `[[inject]]` en `amethysttool.toml`.
- Cada entrada define un `path` (un nombre simple se resuelve junto a `steam.exe`; una ruta absoluta se usa tal cual) y condiciones opcionales — `when_cmdline` (subcadena requerida en el comando de lanzamiento), `when_appids` (restringir a appids concretos) y `all_games` (`true` = todos los juegos, `false` = solo juegos añadidos por Lua). Un DLL se inyecta cuando coinciden *todas* las condiciones que define; varias entradas pueden apuntar al mismo juego y cada DLL se inyecta como máximo una vez.

### Préstamo familiar y juego en remoto
- **Sin omisión de Family Sharing (eliminada en v1.3.6).** Steam valida el préstamo familiar en sus servidores, y descartar sus mensajes de control en el cliente podía provocar el cierre de sesión. AmethystTool ya no toca ese tráfico, así que el préstamo familiar se comporta como Steam lo diseñó (por ejemplo, una biblioteca prestada se bloquea mientras su dueño juega). Los juegos añadidos con `addappid` en Lua no se ven afectados.

### Compatible con juegos protegidos por Denuvo y SteamStub
- Los juegos protegidos únicamente por SteamStub no requieren la configuración de `AppTicket`. AmethystTool puede reutilizar el ticket local de ConfigStore de Steam y falsificar el AppId solicitado a través de una vulnerabilidad de desbordamiento por cuatro (off-by-four ticket parsing vulnerability) en SteamDRMP, sin necesidad de inyectarse en el proceso del juego.
- Los juegos protegidos por Denuvo siguen requiriendo datos explícitos del ticket. En `HKEY_CURRENT_USER\Software\Valve\Steam\Apps\{AppId}`, tanto `AppTicket` como `ETicket` son valores `REG_BINARY`.
- Utiliza `setAppTicket(appid, "hex")` y `setETicket(appid, "hex")` en la configuración de Lua para escribir estos valores en el registro de forma automática.
- La verificación de Denuvo tiene una ventana de validez de 30 minutos. Cuando esta ventana expira, la autorización puede fallar con el código de error de Denuvo `88500005`; actualiza los datos del ticket antes de volver a intentarlo.
- Prioridad de AppTicket: los tickets explícitos tienen la prioridad más alta, incluyendo los tickets configurados por `setAppTicket` y los valores de `AppTicket` ya existentes en el registro. Si no hay ningún AppTicket explícito disponible, AmethystTool recurre a la ruta del ticket falsificado de ConfigStore local.
- Prioridad de SteamID: primero lee `SteamID` como `REG_SZ`(únicamente numérico); si no se encuentra, lo analiza a partir del `AppTicket` explícito.

### Extracción de tickets con `extract_tickets`
La herramienta `extract_tickets` vuelca las cadenas hexadecimales de `AppTicket` y `ETicket` que necesitas para `setAppTicket` / `setETicket`. Ejecútala en una máquina donde Steam esté abierto e iniciado sesión en una cuenta que sea **propietaria** del juego en cuestión.

1. Compila las herramientas (Revisa [Build](#build)); el binario se generará en `build/tools/Release/extract_tickets.exe`.
2. Ejecútalo pasando el AppId del juego como argumento (o ejecútalo sin argumentos e introduce el AppId cuando se te solicite):
   ```powershell
   extract_tickets.exe 1361510
   ```
3. La herramienta leerá la ruta de instalación de Steam desde el registro, cargará `steamclient64.dll` y escribirá todo dentro de una carpeta `<appid>/` junto al ejecutable:
   - `appticket.bin` — ticket bruto de propiedad de la aplicación (binario)
   - `eticket.bin` — ticket cifrado bruto de la aplicación (binario)
   - `tickets.txt` — resumen en texto plano con las cadenas hexadecimales:
     ```
     appid:1361510
     appticket(184 bytes):14000000...
     eticket(143 bytes):...
     ```
   Si un ticket no se puede obtener, se reportará como
   `appticket:null` / `eticket:null`.
4. Pega las cadenas hexadecimales de `tickets.txt` en tu configuración de Lua:
   ```lua
   setAppTicket(1361510, "14000000...")
   setETicket(1361510, "...")
   ```

> **Nota:** Los tickets solo son válidos cuando se extraen de una cuenta que **realmente posee** el juego.

### Estadísticas y logros
- Activa las estadísticas y los logros para los juegos que no poseas.
- Utiliza `setStat(appid, "steamid")` para configurar de qué SteamID se deben extraer los datos de los logros.
- Si no hay ningún `setStat` configurado para una aplicación, AmethystTool consulta `https://stats.opensteamtool.com/{appid}` cuando `[stats] enable_api = true`. **Desactivado por defecto en este fork** (opcional — consulta [Acerca de este fork](#acerca-de-este-fork-amethyst)).
- Prioridad: `setStat` > API de estadísticas cuando está habilitada y devuelve un valor válido > SteamID predefinido `76561198028121353`.

### Online Fix(Reparacion para habilitar el Online)
- Añade `-onlinefix` a los parámetros de lanzamiento de Steam para habilitar el juego en línea basado en el AppId 480 en juegos que utilizan emparejamiento (matchmaking) por salas (lobbies). La limitación actual es que solo se puede ejecutar uno de estos juegos a la vez. Para revertirlo, simplemente elimina -onlinefix de los parámetros de lanzamiento; el juego en línea volverá a la normalidad en el próximo inicio.

## Futuro
- Soporte para la sincronización con Steam Cloud (este es un proyecto enorme).

## Uso
1. Ejecuta `build.bat` desde la raíz del proyecto para compilarlo.
2. Copia los archivos generados `dwmapi.dll`, `xinput1_4.dll` y `AmethystTool.dll` al directorio raíz de Steam.
3. Crea un directorio para Lua (por ejemplo, C:\steam\config\lua) y coloca allí tus scripts de Lua. La DLL los cargará y ejecutará automáticamente.
4. Ejemplo de Lua:
```lua
addappid(1361510) -- desbloquea el juego con appid 1361510

addappid(1361511, 0,"5954562e7f5260400040a818bc29b60b335bb690066ff767e20d145a3b6b4af0") -- desbloquea el juego con appid 1361511, la clave del depósito (depotKey) es "5954562e7f5260400040a818bc29b60b335bb690066ff767e20d145a3b6b4af0" 

addtoken(1361510,"2764735786934684318") -- añade el token de acceso ("2764735786934684318") para el juego con appid 1361510 

setManifestid(1361511,"5656605350306673283") -- fija depotid:1361511 manifest_gid:5656605350306673283, el tamaño por defecto es 0
setManifestid(1361511,"5656605350306673283", 12345678) -- lo mismo, pero con un tamaño explícito

setAppTicket(1361510,"0100000000000000...") -- escribe AppTicket (REG_BINARY) en HKCU\Software\Valve\Steam\Apps\1361510\AppTicket

setETicket(1361510,"0100000000000000...") -- escribe ETicket (REG_BINARY) en HKCU\Software\Valve\Steam\Apps\1361510\ETicket

setStat(1361510, "76561197960287930") -- utiliza los datos de logros del SteamID especificado para el appid 1361510
-- Si no se configura, se utiliza la API de estadísticas cuando está habilitada; de lo contrario se usa el SteamID por defecto 76561198028121353.
```

Los nombres de todas las funciones **no distinguen entre mayúsculas y minúsculas**. `setAppTicket`, `setappticket`, `SetAppticket`, `SETAPPTICKET`, etc., son todas equivalentes. Lo mismo se aplica a cada función registrada (`addAppId`, `AddToken`, `SETManifestid`, etc.).

### Configuración (opcional)
Cambia el nombre de `amethysttool.example.toml` a `amethysttool.toml` y colócalo en el directorio raíz de Steam (junto a `steam.exe`).
Si no se encuentra ningún archivo de configuración, se utilizarán los valores predeterminados integrados; no se creará ninguno de forma automática.
El archivo se supervisa mientras Steam está en ejecución; los cambios válidos se recargan en caliente sin reiniciar Steam.

```toml
[log]
# Solo para compilaciones de depuración (Debug). Niveles: trace, debug, info, warn, error
level = "info"

[manifest]
# API ascendente para los códigos de solicitud de manifiestos de depósito. Opciones: "opensteamtool", "steamrun", "wudrm"
url = "opensteamtool"

# Tiempos de espera HTTP (timeouts) para las solicitudes de manifiestos (en milisegundos)
timeout_resolve_ms = 5000
timeout_connect_ms = 5000
timeout_send_ms    = 10000
timeout_recv_ms    = 10000

[stats]
# Consulta https://stats.opensteamtool.com/{appid} cuando no existe setStat en Lua.
# Prioridad: setStat > API de estadísticas > SteamID predefinido.
# Desactivado por defecto en este fork (opcional: activarlo revela qué apps lanzas).
enable_api = false

# Directorios adicionales de configuración de Lua (opcional).
# Los archivos se cargan después de la carpeta predeterminada <Steam>/config/stplug-in.
# La carpeta predeterminada siempre se carga al final para que los archivos del usuario tengan prioridad.
[lua]
paths = []

# Requiere compilar con -DOST_ENABLE_INJECT=ON; si no, se ignora.
# Inyección opcional de DLL en procesos de juego. Cada entrada [[inject]] se carga
# cuando coinciden todas las condiciones que define.
# [[inject]]
# path = "AmethystToolHook.dll"       # un nombre simple se resuelve junto a steam.exe; una ruta absoluta se usa tal cual
# when_cmdline = "-my_special_hook"   # opcional: requiere esta subcadena en el comando de lanzamiento (por defecto: cualquiera)
# when_appids = [1361510]             # opcional: restringir a estos appids (por defecto: cualquiera)
# all_games = false                   # opcional: true inyecta en todos los juegos, false solo en juegos añadidos por Lua (por defecto: false)

# Espejo (mirror) de metadatos opcional. Consulta "Compatibilidad con versiones de Steam" más abajo.
[remote]
# url_template = "https://tu.servidor/{channel}/{component}/{sha256}.toml"
```

Modo de compatibilidad con Denuvo (desactivado por defecto). Consulta "Modo de compatibilidad con Denuvo" más abajo.
```toml
[compatibility]
denuvo_aliases = false
```
### Migración de configuración

Si actualizas desde el OpenSteamTools upstream (que leía `opensteamtool.toml`), tu configuración se conserva automáticamente. En el primer inicio, si **no** existe `amethysttool.toml` junto a `steam.exe` pero sí existe allí un `opensteamtool.toml`, AmethystTool lo copia a `amethysttool.toml` y registra `Migrated config from opensteamtool.toml to amethysttool.toml`.

- La copia se realiza como máximo una vez y **nunca sobrescribe** un `amethysttool.toml` existente — una configuración que ya creaste con el nombre nuevo siempre prevalece.
- El antiguo `opensteamtool.toml` se **conserva** (se copia, no se mueve), de modo que volver a una compilación anterior sigue encontrando su configuración.
- Solo cambia el nombre del archivo; las claves y valores del TOML permanecen intactos.

Si no existe ninguno de los dos archivos, se usan los valores predeterminados integrados (no se crea ningún archivo).

### Modo de compatibilidad con Denuvo

El flujo oficial de activación de Denuvo (TokeerDRM + **LuaTools Validator**) solo reconoce el motor upstream por sus nombres de archivo junto a `steam.exe`. Como este fork usa `AmethystTool.dll` / `amethysttool.toml`, el validador se detiene con *"Set up your activation engine first"*. `[compatibility]` lo resuelve sin cambiar la identidad del fork:

```toml
[compatibility]
denuvo_aliases = true
```

Al iniciar Steam, AmethystTool crea dos **alias** junto a `steam.exe`:

| Alias | Contenido |
|---|---|
| `OpenSteamTool.dll` | copia byte a byte de `AmethystTool.dll` |
| `opensteamtool.toml` | copia de `amethysttool.toml` con una cabecera marcadora de 3 líneas |

- **Cuándo activarlo:** solo si generas tickets de Denuvo con LuaTools Validator. Para todo lo demás, déjalo en `false` (valor por defecto).
- **La privacidad y el comportamiento no cambian.** AmethystTool sigue cargándose como `AmethystTool.dll` y leyendo `amethysttool.toml`; nada en AmethystTool lee los alias. La función no accede a la red ni al registro: son solo dos copias de archivos locales. Nuestros proxies `dwmapi.dll` / `xinput1_4.dll` nunca cargan `OpenSteamTool.dll`, y si algo más la cargara, la copia queda inerte (solo se ejecuta una imagen de AmethystTool por proceso de Steam).
- **Nunca sobrescribe una instalación real de OpenSteamTool.** Un `OpenSteamTool.dll` / `opensteamtool.toml` existente que AmethystTool no creó se deja intacto y se registra una advertencia. Los alias creados por AmethystTool se actualizan solos tras una actualización.
- **A prueba de fallos.** Si un alias no se puede escribir (permisos, disco lleno), se registra el error y AmethystTool arranca con normalidad.
- **Desactivarlo:** `denuvo_aliases = false` deja de mantener los alias pero no los borra; elimínalos a mano o con el script de abajo. La clave se lee al iniciar Steam (sin recarga en caliente).

**Sin editar el TOML:** el ZIP de la versión incluye `enable-denuvo-compat.ps1`. Ejecútalo una vez (la ruta de Steam se lee del registro; puedes forzarla con `-SteamPath`) y luego ejecuta el validador. `-Remove` vuelve a borrar los alias (solo los que creó AmethystTool).

```powershell
powershell -ExecutionPolicy Bypass -File .\enable-denuvo-compat.ps1
powershell -ExecutionPolicy Bypass -File .\enable-denuvo-compat.ps1 -Remove
```

### Manifiest a través de Lua

Se admiten dos funciones de código de manifiesto:

### `fetch_manifest_code(gid)`

Función básica que recibe únicamente el GID del manifiesto.

### `fetch_manifest_code_ex(app_id, depot_id, gid)` *(recomendado)*
Función extendida que recibe `app_id`, `depot_id` y `gid`. Permite construir endpoints de API que requieran la identificación de la aplicación.

El entorno de ejecución (runtime) en C++ proporciona dos funciones auxiliares de Lua, **solo dentro de `manifest.lua`** (v1.8.1). Los demás archivos `.lua` las ven como `nil` y `fetch_manifest_code*` definido fuera de `manifest.lua` se ignora. `manifest.lua` ve la biblioteca estándar y las funciones del motor tal como estaban antes de ejecutar cualquier script, así que otro archivo no puede sustituirlas; la global de otro archivo solo se alcanza como `_G.name`. Nunca pases `http_get`/`http_post` ni una función de `manifest.lua` a algo leído a través de `_G`: lo controlan otros archivos. En cualquier `.lua`, una función añadida a `string` se llama como `string.x(s)`, no `s:x()`:


| Function | Signature | Returns |
|----------|-----------|---------|
| `http_get`  | `http_get(url [, headers])`       | `body, status_code` |
| `http_post` | `http_post(url, body [, headers])` | `body, status_code` |

`headers` es una tabla opcional: `{["Key"]="Value", ...}`.

**Límites (v1.8.3).** Un script dispone de 5 s de CPU por llamada (la espera en `http_get`/`http_post` no cuenta), 128 MB de memoria Lua y como máximo 16 MB de configuración por archivo (sus cadenas más 64 bytes por operación, y no más de 1 048 576 operaciones); un bucle sin fin, incluso dentro de `pcall`, se detiene con un error y un archivo que excede el presupuesto se descarta. `collectgarbage` y `xpcall` ya no existen (`pcall` sigue), `setmetatable` rechaza `__gc` y `__close`, y `coroutine.close`/`coroutine.wrap` no ejecutan los manejadores `__close` pendientes de una corrutina que terminó con un error (cada uno permitía que un bucle escapara del presupuesto de CPU). Una respuesta se corta, y la llamada falla, al pasar de 256 KB o tras 30 s de lectura. `manifest.lua` parte de un entorno limpio en cada recarga: una función o global de la versión anterior no persiste, y una recarga que produce un error conserva la versión anterior. `addappid` guarda una clave solo si tiene exactamente 64 dígitos hexadecimales.

### Compatibilidad con versiones de Steam

AmethystTool ya no incluye firmas de patrones de bytes (byte-pattern signatures) dentro de la DLL. En su lugar, en cada inicio calcula el hash SHA-256 de `steamclient64.dll` y `steamui.dll` en el disco, y busca un archivo de patrones coincidente en los rastreadores steam-monitor (rama `pattern`).

Orden de búsqueda:

1. **Caché local** — `<Steam>\amethysttool\pattern\<subdir>\<sha256>.toml`. Cada archivo está indexado por el SHA-256 exacto de la DLL, así que una entrada en caché se usa tal cual y no se hace ninguna solicitud. La red solo se consulta cuando no hay caché (normalmente el primer inicio tras una actualización de Steam).
2. **Cadena de espejos** (solo sin caché), probados en orden hasta que uno devuelva HTTP 200:
   1. [`madoiscool/steam-monitor`](https://github.com/madoiscool/steam-monitor) — jsDelivr, luego `git.lua.tools/luatools/steam-monitor` y luego GitHub raw. Va primero porque es el rastreador mantenido activamente.
   2. [`OpenSteam001/steam-monitor`](https://github.com/OpenSteam001/steam-monitor) — jsDelivr y luego GitHub raw. Se mantiene como respaldo; su rama `pattern` no recibe commits desde el 2026-09-06.

   jsDelivr va antes que GitHub raw porque `raw.githubusercontent.com` no es accesible en algunas redes (por ejemplo, China continental), y la búsqueda sin caché ocurre antes de instalar los hooks. Cada espejo tiene 2,5 s para resolver y 2,5 s para conectar. El cuerpo obtenido se guarda en la caché.

El popup de especificación IPC (canal `ipc`) apunta al espejo mantenido activamente: <https://github.com/madoiscool/steam-monitor/tree/ipc/steamclient>.

> **Esquema URI `amethysttool://` — inactivo por defecto.** Los manejadores `amethysttool://redeem` y `amethysttool://refreshachievements[/<appid|all>]` están implementados, pero el esquema solo se registra en el registro de Windows si la compilación define `-DOST_TOKEER_URL=...`. La compilación por defecto no lo registra, porque un manejador de protocolo registrado permite que cualquier página web lance la DLL mediante `rundll32`.

Los espejos son repositorios independientes con cobertura distinta, así que un **404** en uno no detiene el bucle: se prueba el siguiente espejo. Si todos fallan, aparecerá una ventana emergente por única vez mostrando el nombre de la DLL no emparejada, su SHA-256, la ruta de caché esperada y la URL de origen. Solo se desactivarán los ganchos (hooks) vinculados a esa DLL; el resto de AmethystTool seguirá funcionando.

También puedes colocar manualmente un archivo TOML de patrones en el directorio de la caché si conoces la estructura para una compilación determinada; el nombre del archivo debe ser `<sha256>.toml`. Se usará en el siguiente inicio, antes de contactar cualquier espejo.

> Se realiza una breve solicitud HTTPS saliente solo cuando no hay caché (una por cada DLL: `steamclient64.dll`, `steamui.dll`). Los cuerpos descargados son diminutos (~10 KB cada uno) y el proceso se ejecuta en un hilo secundario (worker thread), por lo que nunca bloquea el cargador de Steam.

**Caché autorreparable (v1.3.4).** Si una función *requerida* de un TOML en caché no se resuelve (verías el aviso "Missing Signatures"), AmethystTool vuelve a consultar la cadena de espejos en un hilo secundario, con tiempos de espera cortos y como máximo una vez cada 24 horas por archivo. El archivo en caché solo se reemplaza si la descarga se analiza correctamente, resuelve al menos una función faltante dentro del módulo de Steam cargado y deja idéntica, byte a byte, cada entrada que ya funciona. Los patrones existentes nunca se modifican; solo se añaden o corrigen los que faltan. La actualización solo usa espejos `https://`. Después se te pide reiniciar Steam. Un archivo en caché que no se puede analizar se vuelve a descargar como si no hubiera caché. Una caché sana nunca genera solicitudes, y la solicitud es idéntica a la que ya se hace sin caché (`GET …/pattern/<component>/<sha256>.toml`, sin cuerpo ni datos de cuenta o del equipo). `[remote] revalidate = false` desactiva ambos comportamientos.

#### Uso de un espejo (mirror) diferente

Para la mayoría de los usuarios, la alternativa integrada de **GitHub -> jsDelivr** es suficiente. Si deseas utilizar un espejo privado o un servidor de intranet, configura una plantilla de URL completa. Un espejo personalizado reemplazará las fuentes remotas integradas; la alternativa de la caché local seguirá estando disponible.

La plantilla debe incluir obligatoriamente `{channel}`, `{component}` y `{sha256}`. Los canales utilizados actualmente son `pattern` e `ipc`.

```toml
[remote]
url_template = "https://tu.servidor/{channel}/{component}/{sha256}.toml"
# url_template = "https://fast.jsdelivr.net/gh/OpenSteam001/steam-monitor@{channel}/{component}/{sha256}.toml"
```

### Registro de depuración

Las compilaciones de depuración (Debug) escriben archivos de registro independientes por módulo dentro de `<Steam>/amethysttool/`:

| Archivo | Fuente | Contenido |
|---------|--------|-----------|
| `main.log`          | General | Inicialización, carga de configuración, análisis de Lua, utilidades |
| `ipc.log`           | `LOG_IPC_*` | Comandos IPC, despacho de InterfaceCall, suplantación (spoofing) |
| `netpacket.log`     | `LOG_NETPACKET_*` | Envío/recepción de paquetes de red, despacho de eMsg |
| `manifest.log`      | `LOG_MANIFEST_*` | Descarga de manifiestos, fetch_manifest_code, vinculación de manifiestos |
| `decryptionkey.log` | `LOG_DECRYPTIONKEY_*` | Inyección de claves de descifrado de depósitos (depots) |
| `keyvalue.log`      | `LOG_KEYVALUE_*` | Parcheo de KeyValues (vinculación de manifiestos) |
| `misc.log`          | `LOG_MISC_*` | Captura de punteros del motor, sugerencias de AppId |
| `achievement.log`   | `LOG_ACHIEVEMENT_*` | Solicitudes/respuestas de UserStats, suplantación de steamid |
| `pics.log`          | `LOG_PICS_*` | Inyección de tokens de acceso PICS |
| `package.log`       | `LOG_PACKAGE_*` | Inyección de paquetes, eventos de FileWatcher |
| `onlinefix.log`     | `LOG_ONLINEFIX_*` | Parche en línea (suplantación del AppId 480) |
| `richpresence.log`  | `LOG_RICHPRESENCE_*` | Construcción e inyección de paquetes Rich Presence |
| `steamui.log`       | `LOG_STEAMUI_*` | Diagnósticos de hooks de SteamUI |
| `pipe.log`          | `LOG_PIPE_*` | Handshakes de pipe, inspección de procesos, autorización de Denuvo, inyección de bibliotecas |
| `platform.log`      | `LOG_PLATFORM_*` | Diagnósticos de utilidades de plataforma, incluidas operaciones sobre procesos remotos |

El nivel de registro se controla mediante `[log] level` en `amethysttool.toml`.

### "Configuración de contenido no válida" al instalar un juego añadido por Lua

Antes de cada instalación o actualización, Steam arma la lista de depots del juego. Si esa lista sale vacía para un juego añadido por Lua, AmethystTool hace fallar la llamada a propósito. Steam muestra entonces **Configuración de contenido no válida** (`Failed building depot dependency` en `<Steam>\logs\content_log.txt`). Dejar pasar la lista vacía sería peor: Steam marcaría el juego como instalado sin descargar nada ("0 mounted depots").

La lista vacía viene del estado local de Steam, no del `.lua`. En el caso investigado (Undertale, 391540, noviembre de 2026), la lista quedó vacía durante sesiones enteras de Steam. Steam informaba la misma propiedad para ese juego y sus depots que para los juegos que sí se instalaron. Borrar la caché de información de apps de Steam lo resolvió al primer intento.

Dónde está esa caché depende de la versión de Steam:

- Steam más reciente (visto en 11.36.18.21, diciembre de 2026): la carpeta `appcache\appinfo\`, dividida en 256 archivos `appinfo_00.vdf` … `appinfo_ff.vdf` (magic `0x0756442A`).
- Steam anterior: el archivo único `appcache\appinfo.vdf`. El caso de arriba se investigó con esta disposición.

1. Cierra Steam por completo (icono de la bandeja → Salir).
2. Aparta la caché de información de apps (esa es la copia de seguridad) y borra el manifiesto del juego:
   ```powershell
   $cache = 'C:\Program Files (x86)\Steam\appcache'
   if (Test-Path "$cache\appinfo") { Move-Item "$cache\appinfo" "$cache\appinfo.bak" }
   if (Test-Path "$cache\appinfo.vdf") { Move-Item "$cache\appinfo.vdf" "$cache\appinfo.vdf.bak" -Force }
   Remove-Item 'C:\Program Files (x86)\Steam\steamapps\appmanifest_<appid>.acf' -ErrorAction SilentlyContinue
   ```
3. Abre Steam. El primer inicio tarda más mientras Steam vuelve a descargar la información de las apps.
4. Instala el juego.
5. Si sigue fallando, cierra Steam, ábrelo de nuevo y reintenta. Solo reiniciar también funcionó, pero una vez en seis intentos.

No vuelvas a poner la caché antigua después: trae de vuelta el estado viejo. Steam la reconstruye por sí mismo. En una compilación Debug, `manifest.log` muestra `BuildDepotDependency: app <appid> returned 0 depots` por cada llamada rechazada.

## Antivirus y SmartScreen

AmethystTool funciona cargándose dentro de Steam e instalando hooks en el proceso (mediante Microsoft Detours). Estas son exactamente las técnicas que buscan las heurísticas de los antivirus, así que **es muy probable que una compilación sin firmar sea marcada o puesta en cuarentena** — se trata de un falso positivo inherente a la técnica, no de una prueba de malware. Se ha observado que Kaspersky, Defender y otros ponen en cuarentena las DLL recién compiladas.

### Si tu antivirus elimina o bloquea las DLL

Excluye los tres archivos específicos, no toda la carpeta de Steam — así el análisis en tiempo real sigue activo para todo lo demás que Valve coloca ahí:

- `<Steam>\AmethystTool.dll`
- `<Steam>\dwmapi.dll`
- `<Steam>\xinput1_4.dll`

La mayoría de los antivirus aceptan rutas de archivo individuales en sus listas de exclusión (no solo carpetas); usa esa forma si tu producto la ofrece. Si una compilación ya fue puesta en cuarentena, restáurala y luego añade las exclusiones, o recompila tras excluir las tres rutas. Excluir toda la carpeta raíz de Steam también funciona y es más simple de mantener entre recompilaciones, pero concede más confianza de la que la herramienta necesita — prefiere la exclusión por archivo cuando tu antivirus lo permita.

Windows SmartScreen puede advertir en la primera ejecución porque los binarios no están firmados — es lo esperado en una herramienta autocompilada y sin firmar (ver "Firma de código" abajo para lo que realmente elimina ese aviso).

### Firma de código

Firmar las DLL no cambia lo que detecta la heurística del antivirus (el hooking en proceso se ve igual), pero te permite atribuirte el binario y, con el tipo de certificado adecuado, puede reducir la fricción de SmartScreen con el tiempo.

- **Certificado autofirmado (solo uso personal)** — prueba que la DLL no fue alterada *después de tu propia compilación*, pero no es de confianza para otras máquinas a menos que importen tu certificado. Útil sobre todo para detectar una compilación local corrupta o reemplazada.
  ```powershell
  New-SelfSignedCertificate -Type CodeSigning -Subject "CN=TuNombre" -CertStoreLocation Cert:\CurrentUser\My
  signtool sign /sha1 <thumbprint> /fd SHA256 /t http://timestamp.digicert.com AmethystTool.dll dwmapi.dll xinput1_4.dll
  ```
  `signtool` viene con el Windows SDK; el thumbprint del certificado lo imprime el comando `New-SelfSignedCertificate` de arriba.
- **Certificado de firma de código público** — de confianza para otras máquinas de forma nativa, emitido por una CA como DigiCert, Sectigo o SSL.com. Tiene costo anual y requiere verificación de identidad; es una decisión de quien distribuya compilaciones a terceros, no algo que este proyecto pueda hacer por ti. **Un certificado estándar (OV) *no* elimina SmartScreen de inmediato** — la reputación de SmartScreen de Microsoft se gana con el tiempo/volumen de descargas independientemente de la firma; solo un certificado **EV (Extended Validation)** otorga reputación instantánea, y los EV son el nivel más caro, que exige almacenamiento de la clave en token de hardware/HSM.
- En cualquier caso, firmar una herramienta de inyección/hooking **no garantiza** que el antivirus deje de marcarla — los motores heurísticos reaccionan al *comportamiento* (WriteProcessMemory en otro proceso, hooks IAT/inline), y una firma válida es una señal más, no un permiso que anule las demás.

### Reportar un falso positivo

Si quieres que un proveedor específico deje de marcar tu compilación, repórtalo directamente — consulta [AV_WHITELIST.md](AV_WHITELIST.md) para la checklist y los enlaces de envío (Microsoft Defender, Kaspersky, y otros).

### Si prefieres no añadir exclusiones

Excluye solo archivos que hayas compilado o en los que confíes. Si prefieres no debilitar tu protección, ejecuta la herramienta en un entorno aislado — consulta [TESTING.md](TESTING.md). Puedes auditar exactamente qué envía la herramienta por la red en las secciones [Compatibilidad con versiones de Steam](#compatibilidad-con-versiones-de-steam) y [Acerca de este fork](#acerca-de-este-fork-amethyst).

## Compilación

### Requisitos
- Windows 10/11
- CMake 3.20+
- Visual Studio 2022 with MSVC (x64 toolchain)

### Requisitos de ejecución
- Acceso HTTPS saliente a `cdn.jsdelivr.net` (u otro espejo de la cadena) en el primer inicio tras una actualización de Steam (ver [Compatibilidad con versiones de Steam](#steam-version-compatibility)). Posteriormente se almacena en caché.

### Compilación rápida
```powershell
build.bat
```

### Archivos de salida
- Debug: `build/Debug/AmethystTool.dll`, `build/Debug/dwmapi.dll`, `build/Debug/xinput1_4.dll`

- Release: `build/Release/AmethystTool.dll`, `build/Release/dwmapi.dll`, `build/Release/xinput1_4.dll`

## Descargo de responsabilidad
Este proyecto se proporciona únicamente con fines de investigación y educativos. Eres responsable de cumplir con las leyes locales, los términos de servicio de la plataforma y las licencias de software correspondientes.
