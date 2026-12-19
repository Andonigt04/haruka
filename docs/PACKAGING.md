# Empaquetado e instalación (Linux y Windows)

## Construir los paquetes

Los mismos comandos en Linux y en Windows. En Windows se lanzan desde el "x64 Native Tools Command
Prompt for VS 2022", con NSIS 3 instalado; las librerías las descarga y compila el CMake del motor (ver
[Requirements](https://github.com/Andonigt04/haruka-cpp#requirements) del motor):

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DRELEASE=ON
cmake --build build --config Release --parallel
cpack --config build/CPackConfig.cmake -C Release             # -G <generador> para uno solo
```

| | Linux | Windows |
|---|---|---|
| Sale | `.zip` + `.deb` (`.rpm` con `./build.sh rpm`) | `HarukaEditor-<ver>-AMD64.exe` (NSIS) + `.zip` |
| Instalar | `sudo dnf install packages/HarukaEditor-*.rpm` | ejecutar el `.exe`: accesos en Inicio y escritorio, desinstalador en "Aplicaciones" |
| Desinstalar | `sudo dnf remove HarukaEditor` | desde "Aplicaciones" |
| Dependencias | rpm las deduce del ELF | `SDL3.dll`, `OpenAL32.dll` y el runtime de MSVC van dentro (`InstallRequiredSystemLibraries`) |

El `.rpm` sale con `./build.sh rpm`, que implica `release`. El paquete queda en `packages/` y el layout
portable en `dist/`, sin mezclarse. La máquina que empaqueta necesita `rpm-build`. Las dependencias de
ejecución no se declaran a mano: rpm las deduce del ELF. SDL3 y OpenAL las compila el motor y van dentro del
paquete, en `lib/` junto a `libHarukaEngine.so`; el resto de librerías van estáticas dentro del motor.

`cpack -G RPM` empaqueta el árbol **ya compilado**; no compila desde fuente dentro de `mock`. Es
deliberado: el motor se trae con `FetchContent`, que necesita red, y mock/COPR construyen sin ella. Para
publicar en COPR haría falta un `.spec` con el motor vendorizado en el tarball, y eso es otro trabajo.

El rpm no va firmado. `dnf install` lo acepta; `rpm -i` a secas lo rechaza en Fedora con rpm 6 ("does not
verify: no signature") y pide `--nosignature`.

⚠️ Aún no se ha compilado nunca con MSVC: es lo primero que hay que probar en Windows. El motor y Survival sí
compilan y enlazan para Windows con MinGW (2026-12-19); el editor no se ha probado, y el resultado no se ha ejecutado.

## Dónde queda instalado

| Ruta | Qué |
|---|---|
| `/usr/bin/HarukaEditor` | lanzador (hace `exec` del binario real) |
| `/usr/lib64/HarukaEditor/HarukaEditor` | el editor |
| `/usr/lib64/HarukaEditor/lib/libHarukaEngine.so` | motor con el que se compiló el editor |
| `/usr/lib64/HarukaEditor/assets/shaders/` | shaders SPIR-V |
| `/usr/share/applications/HarukaEditor.desktop` | entrada de menú |
| `/usr/share/icons/hicolor/scalable/apps/HarukaEditor.svg` | icono |
| `/usr/share/mime/packages/HarukaEditor.xml` | tipo MIME de los `.hrk` |
| `~/.config/HarukaEditor/imgui.ini` | layout de paneles, por usuario |

El ejecutable **no** va en `/usr/bin` porque busca sus assets junto al binario
(`SDL_GetBasePath`) y lleva su propia `libHarukaEngine.so`; ese trío viaja siempre junto y
con la misma forma relativa (`exe` · `lib/` · `assets/`), que es lo que resuelve el
`INSTALL_RPATH` (`$ORIGIN:$ORIGIN/lib`). El lanzador de `/usr/bin` hace `exec`, así que
`/proc/self/exe` sigue apuntando al binario real y los assets se resuelven solos.

`libHarukaEngine.so` es una librería **privada**: el `.spec` filtra sus `Provides`/`Requires`
para no anunciarla al resto del sistema ni exigirse un soname que ningún repo sirve.

En **Windows** (`C:\Program Files\Haruka Editor`) es el mismo conjunto con la misma forma relativa,
todo junto al exe porque Windows busca las DLL en la carpeta del ejecutable (no tiene RPATH):

| Ruta | Qué |
|---|---|
| `HarukaEditor.exe` | el editor |
| `HarukaEngine.dll`, `SDL3.dll`, `OpenAL32.dll` | motor con el que se compiló el editor y sus librerías compartidas |
| `vcruntime140.dll` y compañía | el runtime de MSVC: no hace falta el redistribuible |
| `backends\haruka_backend.dll`, `plugins\` | el backend del motor y los plugins |
| `assets\shaders\` | shaders SPIR-V |
| `engine\` | las fuentes del motor (`HARUKA_EDITOR_BUNDLE_ENGINE`, ON por defecto): ver abajo |
| `%APPDATA%\HarukaEditor\` | `imgui.ini` y `engine.json`, por usuario |

## El motor, y por qué el paquete no lo lleva

Aquí van dos motores distintos y conviene no mezclarlos:

- **El del editor** (`libHarukaEngine.so`): con el que está enlazado el binario, dibuja el
  viewport. Va dentro del paquete, no es opcional.
- **El SDK de motor**: el árbol de fuentes contra el que compilan *los proyectos del
  usuario*. Ese **no** viene en el paquete y se resuelve en tiempo de ejecución.

Antes esa segunda ruta era `-DHARUKA_ENGINE_ROOT="<ruta del build>"`: el checkout de quien
compilaba quedaba dentro del binario. En el equipo de desarrollo cuela; en una máquina donde
se instale el rpm, apunta a un directorio que no existe y el fallo sale tarde y mal ("Nuevo
proyecto" crea una carpeta vacía sin `CMakeLists`, y "Compilar" se pone a bajar el motor de
GitHub).

Ahora lo resuelve `EngineSdk` ([src/engine_sdk.h](../src/engine_sdk.h)) al arrancar, en este
orden — el primero que exista gana:

1. `$HARUKA_ENGINE_ROOT` — override por lanzamiento
2. `~/.config/HarukaEditor/engine.json` (Windows: `%APPDATA%\HarukaEditor\engine.json`), campo `"root"` — elección del usuario
3. `/usr/share/HarukaEditor/engine` — SDK instalado por un paquete
4. `<dir del ejecutable>/engine`, `../engine` — layout portable (zip) y el instalador de Windows, que trae ahí las fuentes
5. la ruta de compilación — solo en builds de desarrollo (`../haruka-cpp`)

Para apuntar a un motor cualquiera:

```bash
# por lanzamiento
HARUKA_ENGINE_ROOT=/ruta/al/motor HarukaEditor

# permanente
mkdir -p ~/.config/HarukaEditor
echo '{"root": "/ruta/al/motor"}' > ~/.config/HarukaEditor/engine.json

# o para todos los usuarios de la máquina
sudo ln -s /ruta/al/motor /usr/share/HarukaEditor/engine
```

En Windows el editor instalado crea y compila proyectos con las fuentes de `engine\`, pero la máquina
necesita MSVC: *Compilar* lanza las mismas líneas de cmake, y el CMake del motor descarga y compila las
librerías la primera vez. Con `-DHARUKA_EDITOR_BUNDLE_ENGINE=OFF` el motor no va en el
instalador y hay que apuntarlo a mano.

Si no encuentra ninguno, el editor arranca igual (escenas, viewport, paneles) y avisa por
consola con la lista de rutas miradas; lo que no funciona es crear ni compilar proyectos.

## Usar OTRO motor: el descriptor

El editor no conoce ningún motor concreto. Lee `haruka-engine.json` de la raíz del SDK y con
eso ya sabe crear, compilar y exportar. Plantilla comentada en
[packaging/HarukaEditor.json](../packaging/HarukaEditor.json), instalada en
`/usr/share/doc/HarukaEditor/`:

```json
{
  "api": 1,
  "name": "mi-motor",
  "version": "2.0",
  "template": "plantilla-proyecto",
  "build": { "script": "compilar.sh", "cmakeEngineVar": "MI_MOTOR_ROOT" },
  "runtime": { "binary": "build/mi-runtime" }
}
```

| Campo | Para qué lo usa el editor | Por defecto |
|---|---|---|
| `template` | carpeta que copia al crear un proyecto | `template` |
| `build.script` | script que ejecuta "Compilar proyecto" | `build.sh` |
| `build.cmakeEngineVar` | `-D<var>="<raíz>"` que le pasa a ese script | `HARUKA_ENGINE_LOCAL` |
| `runtime.binary` | binario que copia junto al juego exportado | `build/HarukaEngine` |

Todos los campos son opcionales y las rutas son relativas a la raíz del motor. Lo que falte
se queda con el valor por defecto, que son las convenciones de `haruka-cpp`: un motor **sin**
descriptor sigue funcionando igual que antes. Los que declaran ruta (`template`,
`runtime.binary`) solo se aceptan si existen en disco — un descriptor puede prometer un
runtime que ese checkout aún no ha compilado.

Lo que el descriptor **todavía no** cubre: el editor sigue enlazado contra `HarukaEngine` en
tiempo de compilación (escena, componentes, render del viewport). El contrato cubre el ciclo
de proyecto — crear, compilar, exportar —, no el runtime del propio editor.

## Layout portable (zip)

`./build.sh release` sigue dejando en `dist/` el layout de siempre, todo junto bajo el
prefijo. El layout lo decide `-DHARUKA_INSTALL_LAYOUT=portable|system`; `build.sh` reconfigura
limpio si cambia, porque las rutas de instalación se compilan dentro del binario.

## Exportar un juego (Windows y Linux)

Un juego es su propio ejecutable más su DLL, el motor y sus datos. Sus reglas de instalación están en el
`CMakeLists.txt` del proyecto, y `cmake/HarukaGame.cmake` del motor pone el resto (ver
[Packaging](https://github.com/Andonigt04/haruka-cpp#packaging)).

**Desde el editor:** panel *Game Export*, en
[src/backends/haruka/panels/export_panel.cpp](../src/backends/haruka/panels/export_panel.cpp).
- Elige la carpeta y el tipo (Release o RelWithDebInfo); si quieres instalador, marca la casilla.
- Los pasos corren en un hilo, con barra de progreso, y la salida queda en `<carpeta>/export.log`.
- Cancelar salta los pasos que faltan. El comando que ya está corriendo termina en segundo plano.

**Sin el editor:** `export.bat` (Windows) y `export.sh` (Linux) en la raíz del proyecto. Vienen en la
plantilla y Survival también tiene `export.bat`. Panel y scripts hacen los mismos pasos:

```bat
cmake -S . -B build-export -DRELEASE=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build-export --config Release --parallel
cmake --install build-export --config Release --prefix <carpeta>
cpack --config build-export\CPackConfig.cmake -C Release -B <carpeta>-installer   rem opcional
```

- El árbol `build-export` va aparte del de desarrollo (`build`): exportar no cambia el build con el que
  se juega en el editor. La primera vez compila también el motor.
- `RELEASE=ON` enciende las reglas de instalación de los juegos que las condicionan, como Survival. La
  plantilla instala siempre y no lo necesita.
- El panel pasa además `-DPROJECT_NAME` y la ruta del motor activo, igual que *Compilar*. En los scripts
  ya vienen escritos en el `CMakeLists.txt` del proyecto.

La carpeta queda lista para ejecutar o comprimir:

- el `.exe` del juego y `<Juego>.dll`;
- `HarukaEngine.dll`, `SDL3.dll` y `OpenAL32.dll`;
- el runtime de MSVC;
- `assets\` con los shaders, y `scenes\`;
- en Survival, además, los mapas `.hmap`.

El instalador (`<Juego>-<ver>-setup.exe`, con NSIS) añade accesos y desinstalador. En Linux, el
paquete es un `.tar.gz`.

En desarrollo, `bin\assets\<dir>` y `bin\scenes` son *junctions* (`mklink /J`) a las fuentes: no
necesitan permisos de administrador y un cambio en un asset se ve sin recompilar.
