# installer/payload/ — 内嵌镜像的落盘位置

这个目录里的 `.gz` 与 `payload-manifest.json` 是**构建产物**，由
[`../tools/pack-payload.ps1`](../tools/pack-payload.ps1) 从服务器产出的 raw 镜像生成，
已被 `installer/.gitignore` 忽略（`payload/*.img.gz`、`payload/payload-manifest.json`）。
新克隆的仓库里这个目录可能只有本文件——那是正常的，publish 之前先跑一次打包脚本。

```powershell
# 在仓库根执行
powershell -NoProfile -ExecutionPolicy Bypass -File installer\tools\pack-payload.ps1 `
         -ImagePath G:\EasyEFI\dist\easyefi-integrated.img
```

产物两件套：

| 文件 | 内容 |
|---|---|
| `easyefi-integrated.img.gz` | gzip 后的整张 raw 镜像（APP 用 `<EmbeddedResource>` 嵌进 exe） |
| `payload-manifest.json` | `{ imageBytes, sha256, compressed:"gzip", builtAt, git }`，字段含义见 `../CORE-API.md` |

## 交付前必查：这是真镜像还是占位产物

payload 曾经由**合成镜像**（本机自测时造的 384 MiB 假盘）生成过一次，用来验证压缩链路。
合成镜像的 `sha256` 是
`573c78ac4dbfed2edbf91ecbe1697bc8669755e0463ae2483fda70fdc302ebd9`。

所以打包前做一次比对即可判定：

```bash
sha256sum dist/easyefi-integrated.img          # 与 payload-manifest.json 的 sha256 必须一致
node -e 'const j=require("./installer/payload/payload-manifest.json");console.log(j)'
```

**两者不一致 = 当前 payload 是占位产物，绝对不能 publish 出去**，重跑上面的
`pack-payload.ps1` 覆盖它即可。真镜像刷出的 exe 才会引导出 EasyEFI；合成镜像刷出来是一块
结构正确但没有固件的空盘。

细节（判据、压缩比实测、未验证项）见 [`../../docs/installer.md`](../../docs/installer.md)。
