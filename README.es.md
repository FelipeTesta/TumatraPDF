[English](README.md) · **Español**

> **Última actualización:** 2026-11-23 · base: [README.md](README.md) `v1.0.20`
<!-- readme-sync: source-blob=c869832b4deac556223d63b10eadda8d0d26b0ca version=1.0.25 synced=2026-12-13 -->

# TumatraPDF

Un lector de PDF para sesiones largas y un motor de flashcards integrado (en desarrollo).

## 📹 Míralo en acción

<a href="https://youtu.be/1lx40vES_sk" target="_blank" rel="noopener"><img src="https://img.youtube.com/vi/1lx40vES_sk/maxresdefault.jpg" alt="Presentación de TumatraPDF"></a>

## Créditos

Este proyecto es un fork de **SumatraPDF** — un lector de PDF ligero, rápido y de código abierto para Windows.

- **Repositorio original:** [github.com/sumatrapdfreader/sumatrapdf](https://github.com/sumatrapdfreader/sumatrapdf)
- **Autor principal:** [Krzysztof Kowalczyk (kjk)](https://github.com/kjk)
- **Versión base utilizada:** Pre-release `3.7.20958`

## 🆕 Funciones

Las funciones de abajo fueron desarrolladas sobre SumatraPDF y **no existen en la versión original**. Siguen la misma filosofía del proyecto: código nativo en C/C++, interfaz Win32, sin dependencias externas.

> **Nota para Krzysztof Kowalczyk** (creador de SumatraPDF): estas funciones se implementaron como **parches directos en `sumatrapdf-src/src/`** — el código upstream se conserva en `sumatrapdf-src/`. Los directorios `src/features/` y `src/hooks/` **no existen**. Puedes incorporar cualquiera de ellas a SumatraPDF oficial sin problema.

---

### Lectura

#### EYE STrESS
Controles de brillo y contraste para leer sesiones largas en pantalla.
* `Invert`: ya existía en la aplicación original. Solo se agregó un botón de encendido/apagado.
* `Contrast` `+` `-`: **función nueva**:
	* **PDF**: agrega un filtro negro ajustable sobre todas las páginas
	* **Markdown**: cambia el color de las letras a tonos más oscuros
#### AutoScroll con temporizador y ETA
- `[] Timer` `Autoscroll` `+` `-` Desplazamiento automático continuo, con velocidad ajustable y temporizador.
	- `F9`: iniciar/detener
	- `F7 (bajar velocidad) / F8 (subir velocidad)`: ajustes rápidos
- `Autoroller` El mismo botón `Autoscroll`, el modo se elige con un CLIC DERECHO (la etiqueta cambia `Autoscroll` <-> `Autoroller`): `F9` inicia/detiene, `F7`/`F8` cambian la velocidad, `Ctrl` pausa. Una línea horizontal desciende mientras la CONTINUACIÓN de la posición actual se revela por encima de ella: la página no se mueve. El hueco entre la línea y el contenido revelado se configura en el diálogo `Trim Config`. Funciona junto con `Trim:on` / `Two Columns:on`.
- `ETA`: tiempo estimado para terminar el libro según la velocidad actual
- Mantener `Ctrl`: pausa rápida → se reanuda al soltar
- `[x]` 5m `Timer`: ingresa el tiempo que quieres que dure tu sesión de lectura

> `Autoscroll:on` alimenta los _datos del perfil_ con tu tiempo de lectura, que se refleja en `Home`/`Graphs`
> La última velocidad usada se conserva para cada documento
> Funciona en PDF y Markdown

También funciona junto con otras herramientas: `Two Columns:on` `Trim:on` `Invert` `Contrast`, etc.
#### Two Columns
División rápida de documentos en dos columnas para lectura continua a una sola columna.
* `Two Columns`: divide cada página en dos páginas virtuales izquierda/derecha y las apila en orden vertical, así no tienes que desplazarte horizontalmente.

También funciona junto con otras herramientas: `Autoscroll:on` `Trim:on` `Invert` `Contrast`, etc.

> Cuando `Autoscroll:on`
* Mantener `Shift`: detiene rápidamente el _autoscroll_ y vuelve al diseño original de la página para que puedas leer gráficos o tablas de página completa entre las columnas (diseño muy común en libros educativos)
- Mantener `Ctrl`: pausa rápida → se reanuda al soltar
#### Trim
* `Trim`: elimina rápidamente los espacios vacíos al inicio y al final de las páginas, optimizando la lectura cuando los botones `Autoscroll` / `Two Columns` están activos.
* `Trim Config`: dibuja _líneas rojas_ arrastrables para ajustar rápido los límites de la página.
- Se recuerda por documento; los archivos nuevos empiezan sin trim.

También funciona junto con otras herramientas: `Two Columns:on` `Autoscroll:on` `Invert` `Contrast`, etc.
#### Hold

- `Hold`: guarda rápidamente tu posición de lectura para que puedas ir a otra sesión del libro y volver justo donde te detuviste.

#### Etiqueta de capítulo flotante

- Una etiqueta flotante muestra el capítulo en el que estás (ruta de capítulo/subcapítulo), acortada para que quepa en la ventana; el largo máximo es un ajuste (`FlashcardChapterMaxChars`, predeterminado 30 caracteres — los títulos con acentos nunca se cortan a la mitad). También muestra el capítulo del que vienes en una segunda línea sobre la actual. La etiqueta elige el capítulo cuyo rango de páginas contiene la página actual, y se dibuja en su propia superposición para no ocultar la ETA del autodesplazamiento. Un documento sin marcadores no muestra etiqueta.
___
### FLASHCARDS
Tarjetas estilo Anki creadas dentro de documentos PDF.
#### Creación
Crea tarjetas rápido (estilo cloze) dentro de PDFs. Dibuja una máscara de resaltado sobre el texto o la región del PDF.
- `Selección de texto`→`botón flotante de flashcard (tecla 's')`: convierte selecciones de texto en tarjetas (estilo cloze)
- Mantener `Ctrl` + `arrastrar un rectángulo` → `tecla s`: convierte el rectángulo en una tarjeta (estilo ocultamiento de imagen)
- `Alt`: permite varias selecciones de texto/rectángulo → `tecla s` → una sola tarjeta con el grupo
- `Ctrl` + `clic` en el resaltado de una flashcard: abre la _lista de flashcards_

#### Barra de herramientas FLASHCARDS
Barra secundaria que te permite estudiar las tarjetas dentro de este PDF. Algoritmo de repetición espaciada SM-2.
- `Study`: inicia el renderizado de máscaras y el proceso de evaluación. Califica las tarjetas con los números `1-4`. Calificar es instantáneo — no hay más congelación mientras se reconstruye la página.
- `Focus`: Re-centra la tarjeta activa verticalmente en el viewport (enmascarada o revelada). Sin efecto secundario en el estado de estudio.
- `1`: Otra vez | `2`: Difícil | `3`: Bien | `4`: Fácil
	- Calificar las tarjetas cambia el tiempo de repaso para las próximas sesiones.
	- Es recomendable buscar información sobre `spaced repetition` y `Anki`.
- `Delete`: elimina la _tarjeta_ activa
- `Order`: modifica el orden de las tarjetas _repasadas_ y _nuevas_
- `List`: tarjetas dentro de este documento
- `Filter`: repasa tarjetas de una región específica o de un capítulo (marcadores) de un documento, O estudia entre varios documentos abiertos en la misma **sesión** — el diálogo lista los documentos de la sesión con su número de tarjetas y un interruptor "Session study" estudia toda la sesión de una vez; **Apply** aplica el filtro y cierra el diálogo, y los documentos que desmarques se recuerdan la próxima vez que lo abras
- `Import`:
	- convierte resaltados normales en flashcards (los duplica para conservar el formato original)
	- importa tarjetas del **mismo documento** editadas por otra persona. Puedes dividir las tarjetas para trabajar con tus compañeros de estudio e importar las suyas en un único archivo compartido.
- `Session`: muestra los últimos documentos con tarjetas en los que estudiaste recientemente

> Las flashcards usan el mecanismo normal de resaltados, así que cualquier tarjeta guardada dentro de un documento sigue siendo un PDF normal y se puede abrir en cualquier otro programa
> Puedes 'ver' las regiones marcadas como flashcards en otros programas de PDF, pero solo podrás estudiarlas dentro de `Tumatra PDF`

El historial de estudio se guarda dentro de una carpeta `Profile Data` que puedes cambiar en `Profile Sync`. También puedes ubicarla en una carpeta sincronizada en la nube, como _Google Drive_, y compartirla entre varias PCs (solo Windows por ahora — multiplataforma es un objetivo futuro).

### Pestañas y sesiones ⭕🟢

#### SESIONES
Sincroniza _sesiones_ para abrir rápido varios documentos que usas con frecuencia en distintas sesiones de estudio. Restaura cualquier grupo al iniciar o cuando quieras; los grupos se sincronizan automáticamente al agregar, quitar o cerrar pestañas.
- `⭕`: sesión no sincronizada. Cualquier libro abierto aquí no se recuperará si cierras la ventana.
- `🟢`: sesión sincronizada. Los libros de esta sesión se recordarán cuando vuelvas a abrirla.
- `New Session`: crea una nueva sesión sincronizada para recuperar tus archivos habituales y guardar el tiempo de lectura y de estudio de flashcards dentro de esta sesión.
- `Clic en ⭕/🟢` → abre la lista desplegable → `clic derecho`:
	- `Open in new window`: abre una ventana nueva con todos los libros sincronizados
	- `Rename`
	- `Delete`
- `Ctrl+N` inicia una ventana no sincronizada.
- `Alt+clic` en las pestañas para cerrar documentos — el botón `[x]` fue eliminado

### Estadísticas y perfil

#### Estadísticas de lectura
- La lectura con `autoscroll` se registra por documento y por día, y se muestra en un panel `Home`.
- Ranking de más leídos, totales de Hoy/Total, mapa de calor de 365 días y gráfico anual; el total maestro sobrevive al renombrar o mover un libro.

#### Memoria y sincronización del perfil
- Todo el tiempo de lectura, los datos de flashcards y el estado por libro en un único `tumatraPDF-data_1.json` que se puede exportar, importar y sincronizar (por ejemplo, con Google Drive).
- El botón "🔁 Sync" de `Home` abre la ventana `Profile Sync`; 9 copias de seguridad locales rotativas; el ajuste `profileDataDir` apunta a una carpeta sincronizada; importación de portable→instalado.
- `Profile Sync`: define la carpeta de datos (una sola raíz para perfil + copias + estadísticas + estudio), fusión correcta (conserva el total diario mayor y el estado más nuevo por tarjeta), interfaz honesta con una línea de estado y copias de seguridad navegables por teclado.

### Edición

#### Edición de imágenes (clic derecho sobre una imagen)
- `Replace Image`, `Edit With Paint`, `Crop/Resize` y `Copy Image` al portapapeles — se muestran solo cuando hay una imagen bajo el cursor.
- Los cambios de `Crop/Resize` se escriben de vuelta en el PDF al guardar; la proporción se conserva arrastrando con `Shift`.

#### Edit mode
- Pega una imagen del portapapeles en la página actual y ubícala con un clic; arrastra los tiradores para moverla o recortarla; `Apply` escribe los cambios en el PDF.
- Se activa y desactiva desde la barra de herramientas; es mutuamente excluyente con `Arch Tools` y `Flashcards`.

#### Capture tool (Shift+S)
- Dibuja un rectángulo sobre la página para capturarla al DPI del documento y copiarla al portapapeles.
- Funciona en la página donde empezó el arrastre; se cierra automáticamente después de capturar; `Esc` cancela.

#### Arch Tools (escala y medición)
- Para PDFs de arquitectura: dibuja una línea, ingresa su longitud real y luego mide x/y/longitud en unidades reales.
- `Radius` (arco de 3 clics) y `Ref Line` (línea guía de página completa); borra líneas individuales con `E`.
- Las restricciones de conflicto evitan que `Arch Tools`, `Flashcards`, `AutoScroll`, `Scan Mode` y `Trim` se superpongan.

#### Barra lateral de marcadores editable
- Agrega marcadores para la página actual; con clic derecho puedes `Rename`, `Delete` o `Update`; arrastra para reordenar y aplicar sangría con una línea guía blanca.
- Los cambios se guardan en el PDF al guardar y se conservan al reabrir.

### Actualización

#### Sistema de actualización AUTOMÁTICA
- La aplicación consulta a diario sus propias GitHub Releases (`update.txt`) en lugar de las comprobaciones de SumatraPDF upstream; descarga, valida (cabecera MZ + tamaño) y se reemplaza a sí misma (portable) o ejecuta el instalador (instalado).
- Totalmente aislada de SumatraPDF upstream: directorio, claves de registro, archivo de ajustes y nombre del exe propios.

---

## Descarga y sistema de actualización

- **Releases:** compiladas por GitHub Actions a partir de etiquetas `v*` — descarga `TumatraPDF-portable-win64.exe` (solo ejecutar) o `TumatraPDF-install-win64.exe` (instalador) desde [Releases](https://github.com/FelipeTesta/TumatraPDF/releases)
- **Actualización automática en la app:** comprobación diaria del `update.txt` del repositorio; cuando existe una versión más nueva, la app la descarga, la valida y se reemplaza a sí misma (portable) o ejecuta el instalador (instalado). Sin instalador y sin permisos de administrador para la versión portable.
- **Aislamiento:** instalar TumatraPDF NO toca una instalación existente de SumatraPDF upstream (directorios, claves de registro, nombres de exe y de ajustes separados).
- **Privacidad:** la única llamada de red que la app hace por su cuenta es el GET de comprobación de actualización a este repositorio. Se eliminó toda la recolección de datos de SumatraPDF upstream (subida de fallos, descarga de símbolos, enlaces de traducción) — los volcados de fallos quedan locales.

### Windows puede preguntar antes de ejecutar

TumatraPDF no está firmado con código, así que la primera vez que Windows ejecuta un archivo descargado de internet puede mostrar una advertencia ("Windows protegió tu PC") y pedir confirmación.

Haz clic en "Más información" -> "Ejecutar de todos modos"; o haz clic derecho en el archivo -> Propiedades -> marca "Desbloquear" al final -> Aplicar; o en PowerShell: `Unblock-File .\TumatraPDF-portable-win64.exe`.

La versión instalada advierte solo una vez (el instalador elimina la marca de descarga); la versión portable deja de advertir después del primer lanzamiento. Si Defender pone el archivo en cuarentena en su lugar, compara su SHA-256 con los hashes publicados en las notas de la versión y abre un issue si difieren.

## Arquitectura

Basado en SumatraPDF:
- **Lenguaje:** C, C++
- **Compilación:** Premake5 → Visual Studio 2022
- **Interfaz:** API nativa Win32
- **Motor PDF:** MuPDF
- **Formatos:** PDF, EPUB, MOBI, CBZ/CBR, FB2, CHM, XPS, DjVu, Markdown (.md/.markdown)

## Estado

Historial + correcciones: ver [CHANGELOG.md](CHANGELOG.md) y [LOG.md](LOG.md).
