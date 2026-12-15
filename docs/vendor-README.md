# ListenAI hifi4-base: original README

The README of ListenAI's `hifi4-base` SDK as imported in the first commit (`460f9fe`),
kept for reference. Its `cmake/sdk.py` tooling and the `app` template are not part of this
repository; `cmake/sdk.cmake` and `apps/hello_world` replace them.

---

hifi4-base
==========

HIFI4 基础工程。

## 环境需求

1. Linux
2. Python 3
3. [CMake](https://cmake.org/)
4. [Ninja](https://ninja-build.org/)
5. XtensaTools

## 快速上手

```sh
export XT_DEVTOOLS=/path/to/xtensa/tools
export XTENSAD_LICENSE_FILE=10086@license

# 下载基础工程
git clone https://cloud.listenai.com/listenai/hifi4-base.git --recursive
cd hifi4-base

# 编译 hello world
python3 ./cmake/sdk.py build -t xtensa -p app
```

## 最佳实践

`app` 目录是一个最小项目，可以作为工程模板使用。工程可以脱离 hifi4-base 在独立的仓库中管理。

```sh
export TOOLCHAIN_VARIANT=xtensa
export XT_DEVTOOLS=/path/to/xtensa/tools
export XTENSAD_LICENSE_FILE=10086@license
export HIFI4_BASE=/path/to/hifi4-base

cd /path/to/your/project
python3 $HIFI4_BASE/cmake/sdk.py build
```

详细用法可查阅 `sdk.py --help`
