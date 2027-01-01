# Building V1.0.1-rc.10

The source is the commit with the tag `V1.0.1-rc.10`.

| | |
|---|---|
| ESP-IDF | v5.5.2 |
| Node.js | version 22 with npm; the build also makes the AxeOS web interface |
| LVGL | version 9.3.0, placed in `components/lvgl__lvgl/` (step 3) |
| Other tools | git, bash, curl, unzip; Python 3 comes with ESP-IDF |
| Network access during the build | the ESP Component Registry (as listed in `main/idf_component.yml`) and the npm registry |

## Steps

1. Take the source at the tag. The version that the miner shows comes from `git describe`, so the tag matters.

   ```sh
   git clone https://github.com/ustarminer/StarMiner.git
   cd StarMiner
   git checkout V1.0.1-rc.10
   ```

2. Load ESP-IDF v5.5.2.

   ```sh
   . $HOME/esp/esp-idf/export.sh
   ```

3. Put LVGL 9.3.0 into the project.

   ```sh
   curl -fL -o /tmp/lvgl-9.3.0.zip https://components-file.espressif.com/components/lvgl/lvgl/9.3.0/lvgl__lvgl-v9.3.0.zip
   echo "414f35a6cbeb4313ac2ca8324aa2e6c427cfd72acd9e66b172c77be1d9625dfd  /tmp/lvgl-9.3.0.zip" | sha256sum -c -
   mkdir -p components/lvgl__lvgl && unzip -q /tmp/lvgl-9.3.0.zip -d components/lvgl__lvgl
   ```

4. Build.

   ```sh
   ./package_with_config.sh --release --non-factory --lt-upgrade 601a
   ```

The files are in `firmware/release/nofactory/`: the complete image, and in `ota/` the application and the web interface. The image holds the version and the time of the build, so it is not the same to the byte as the file that was shipped.

The guide of the present firmware shows [how to build in Docker](https://github.com/ustarminer/StarMiner/blob/main/BUILD.md#building-in-docker) and [how to put a build on the miner](https://github.com/ustarminer/StarMiner/blob/main/BUILD.md#installing-a-build). For daily use, please take the [present firmware](https://github.com/ustarminer/StarMiner/releases).
