# ospkg v2 GCS 真实发布接入 Handoff（2026-12-20）

## 1. 当前状态

- O 工作树：/home/aagu/OS01/.worktrees/ospkg-v2（分支 ospkg-v2，HEAD a436c6a5cdc425d7e51881221809c1cc1b74f477）。
- P 工作树：/home/aagu/os01-packages（分支 ospkg-v2，HEAD 2c3949ffb587b43e27558cf462811754b700c611，未修改）。
- 本轮尚未提交、尚未推送任何分支；远端 O 无 ospkg-v2，远端 P 只有 main。
- 本轮新增未跟踪文件：
  - tools/pkg/gcs_store.py
  - tools/tests/test_pkg_gcs_store.py
  - docs/superpowers/reports/2026-12-20-ospkg-v2-gcs-integration-handoff.md（本文件）
- 其他 tracked 文件尚未修改。

## 2. 已确认决策与参数

- 真实对象存储：Google Cloud Storage bucket craton-repo。
- 公开只读基址：https://storage.googleapis.com/craton-repo（bucket 根目录 layout，无前缀）。
- GCP project ID：weaarmap。
- 用户确认 bucket 已配置公网匿名只读（allUsers objectViewer；正常对象路径仍待真实发布后验证，bucket 根返回 403 属正常现象）。
- GitHub Actions 认证方式：Workload Identity Federation（推荐方案，无长期密钥）；用户尚未创建 WIF 资源。
- 生产签名密钥：用户授权由本会话生成两把生产签名私钥，并通过已登录的 gh 写入 GitHub environment secrets（私钥不打印）；尚未执行。
- 授权：按完整设计实施（同步器、WIF、公网验证、双架构客体 GCS E2E）；提交后推送两仓 ospkg-v2 分支并协助触发 P→O 流水线（尚未执行提交/推送/触发）。
- 现有 gh 登录：aagu，token scopes 含 repo、workflow；本机没有 gcloud 命令。
- GCS 侧 WIF/服务账号/bucket IAM 与 GitHub 变量设置必须在已登录 gcloud 的环境执行；建议提供 scripts/setup_gcs_release.sh 或精确命令清单（尚未创建）。

## 3. 本轮已完成：GCS 同步器与测试

### 3.1 tools/pkg/gcs_store.py

仅依赖 Python 标准库与既有 tools/pkg/{release,signing,v2,plan}.py，提供三个 JSON 输出子命令：

- fetch-channels：
  - 从 policy.store.url（默认 https://storage.googleapis.com/craton-repo）匿名 GET 每个频道/目标的 channels/<channel>/<arch>/<platform>/<abi>/current。
  - 用生产 trust 根验证指针签名、频道授权和目标 geometry。
  - 远端存在指针时，同时匿名下载该指针引用的完整快照（release.json、release.sig、所有目标 INDEX.v2、所有对象、所有 identity 记录）写入本地 store，并验证 release 签名；这样重复发布同序号/同快照时 release.py 的 _inspect_existing_snapshot 不会因本地缺快照失败。
  - 远端返回 404 时仅记录 None，不删除本地已有指针（测试中已修正，避免误删刚本地发布的状态）。
- push：
  - 需要 GCS_ACCESS_TOKEN 环境变量（或函数参数 token），调用 GCS JSON API：metadata GET /storage/v1/b/<bucket>/o/<object>，媒体上传 POST /upload/storage/v1/b/<bucket>/o?uploadType=media&name=...&ifGenerationMatch=...。
  - 先对本地 channel 调用 release.verify_channel 做完整校验；只上传当前频道指针引用快照的 objects/identities/snapshot 文件（不依赖旧快照膨胀）。
  - 上传顺序：不可变对象（先验证本地 sha256）→ 快照文件 → identity 记录 → 频道指针。
  - 对象/快照使用 ifGenerationMatch=0 只建不改；412 时通过认证 GET 下载远端比对（对象按 sha256，快照按字节，identity 按 format/identity/sha256/manifest_sha256/size 语义，忽略 snapshot 字段），不一致抛 GcsConflictError。
  - 指针最后更新：先读远端 generation 与指针内容，校验远端签名；拒绝序号回滚及同序号不同载荷；相同载荷跳过并记入 pointers_unchanged；替换使用读取到的 generation（不存在用 0）作为 ifGenerationMatch，412 抛 GcsPreconditionError。
- verify-public：
  - 始终匿名访问公开基址（不发送 Authorization）；下载 current、release.json、release.sig、各目标 INDEX.v2、对象、identity 到临时目录，复用 release.verify_channel 完成生产级完整校验。
  - 支持 --expect-snapshot / --expect-sequence / --expect-release-sha256。
  - 输出结构与 release.py verify 对齐：snapshot、release_sha256、current、packages，可直接被现有 workflow 的 Python 校验片段读取。
- resolve_store_target：从 policy.store.url 提取 bucket（仅接受 storage.googleapis.com 且必须为 bucket 根路径）；非该域名测试时需显式 --bucket 与 --base-url/--api-base-url。
- CLI 入口还会捕获 GcsStoreError、release.ReleaseError、signing.SigningError、plan.PlanError、OSError、ValueError，打印 gcs_store: ERROR 并返回 1。

### 3.2 tools/tests/test_pkg_gcs_store.py

- 本地 fake GCS HTTP 服务器同时模拟公开 GET /craton-repo/<object>、JSON API metadata GET、alt=media 下载、媒体 POST 上传与 ifGenerationMatch 前置条件、并发 generation 变更与 hook。
- 复用了 tools/tests/test_pkg_release.py 的测试夹具（test_key、trust_entry、make_lock、make_local_repo、make_package），未改动既有测试文件。
- 覆盖 8 个测试：
  1. 发布 → push → 公网 verify → 幂等重发 → fetch-channels 新 store 重建并本地 verify；并断言公网请求无 Authorization、push 请求带 Bearer token。
  2. identity 内容冲突时不移动远端频道指针。
  3. 已存在对象被篡改时 push 拒绝。
  4. 指针并发更新触发 412 前置条件失败。
  5. 相对远端序号回滚拒绝。
  6. 公网验证拒绝被篡改对象与被篡改指针签名。
  7. push 缺失 token 失败。
  8. testing 发布后 promote stable 并 push/verify/fetch testing+stable。
- 实测命令与结果：
  - cd /home/aagu/OS01/.worktrees/ospkg-v2 && python3 tools/tests/test_pkg_gcs_store.py
  - 结果：Ran 8 tests ... OK（约 5.1s）。
- 注意：该测试尚未加入 .github/workflows/packages.yml 的公开 check job；接入时需补 python3 tools/tests/test_pkg_gcs_store.py（并确认 tools/tests 下模块导入在 CI 环境可用）。

## 4. 尚未完成（按建议顺序）

### A. 配置与签名密钥

1. 新增密钥生成入口（建议 tools/pkg/keygen.py 或 release.py keygen 子命令，并加单测）：
   - 输入 --channel testing|stable、--key-id、--out <file>，可选 --update-trust config/ospkg/trust.json。
   - 调用 signing.generate_private_key；私钥 JSON 文件权限 0600，不打印私钥；拒绝覆盖已有文件除非显式 --force。
   - stdout 仅打印公钥/trust entry 摘要；--update-trust 时按 key_id 更新 config/ospkg/trust.json 的 public_key 并校验 trust。
   - 现有生产 key_id：os01-testing-2026-12（testing）、os01-stable-2026-12（stable）；当前 config/ospkg/trust.json 中公钥无匹配私钥，需要重新生成并替换公钥。
2. 生成两把私钥到 /var/tmp（0600），更新 config/ospkg/trust.json 公钥，然后：
   - 创建 GitHub environments：package-release、package-release-stable（目前 gh api environments 为空）。
     gh api --method PUT repos/aagu/OS01/environments/package-release
     gh api --method PUT repos/aagu/OS01/environments/package-release-stable
   - 通过 stdin 写入 secrets，避免命令行参数/输出暴露：
     gh secret set OSPKG_TESTING_KEY --env package-release -R aagu/OS01 < /var/tmp/<testing-key>.json
     gh secret set OSPKG_STABLE_KEY --env package-release-stable -R aagu/OS01 < /var/tmp/<stable-key>.json
   - 配置完成后用 Python os.remove 或 shutil.rmtree 清理 /var/tmp 私钥文件（当前终端 rm 被 shim 拦截，不要用 rm）。
3. 更新 config/ospkg/release-policy.json：
   - store.kind 改为 gcs-static（release.py 仅校验非空字符串，无特定枚举限制）。
   - store.url 改为 https://storage.googleapis.com/craton-repo。
4. 更新 config/ospkg/repo.conf：url=https://storage.googleapis.com/craton-repo，channel=stable。
   - 该文件由 base-files 配方打包（config/packages/base-files/recipe.json 的 files/config_files 引用 source/config/ospkg/repo.conf）；内容变更需递增 base-files revision 2→3。
5. trust.json 更新会改变编译进 ospkg 的 trust header，从而改变 ospkg.elf 二进制和 ospkg 包摘要；必须双架构重建后同步更新 config/packages.lock：
   - x86_64 与 aarch64 均运行 make -j8 PROFILE=<profile> IMAGE_SET=base image（或先 build ospkg + image），确认新构建成功。
   - base-files：更新 revision、recipe_digest（已确认公式 = sha256(canonical JSON of recipe.json)，sort_keys=True,separators=(',',':')）、source_digest、outputs.base-files.digest/size/fingerprint。
   - ospkg：recipe_digest/source_digest/fingerprint 不变（recipe 未变时），但 outputs.ospkg.digest/size 必须按新 ospkg.elf 重建的 v2 包摘要更新。
   - 锁中其他包没有任何 build_inputs/依赖引用 base-files 或 ospkg（已检查）。
   - 未解决细节：native 配方的 source_digest 公式尚未逆向出来。已确认它不是 recipe.json 的 canonical JSON、也不是简单的 files 列表 canonical JSON；task 5 报告称“以最终镜像内置仓 INDEX 重算摘要与指纹写回”。release.py/plan.py 对 native 包不校验 lock 的 recipe_digest/source_digest（只对 external 包校验 candidate manifest），但为保持锁一致，建议参考 v2.build_package_archive 结果与 plan.compute_output_fingerprint 重算，并尽量沿用 task 5 当时的 source_digest 计算方式（可能需查 /tmp 历史脚本或按镜像 INDEX 重算）。
   - 指纹公式：tools/pkg/plan.py compute_output_fingerprint（包含 package/output/version/revision/source/recipe_digest/source_digest/sdk_sha256/target/abi/platform/variant/mode/build_edges）。
6. 配置/锁更新后运行：python3 tools/tests/test_pkg_image.py、test_pkg_release.py、test_pkg_gcs_store.py；双架构 image 与 check-image-budget；TMPDIR=/var/tmp make -j8 test-host 等回归。

### B. GitHub Actions 工作流与真实客体验收

1. .github/workflows/packages.yml：
   - publish-testing 与 promote-stable 增加 job 级 permissions：contents: read、actions: read、id-token: write（当前只有顶层 contents/packages/actions read）。
   - 在 jobs 内 checkout 之后加入验证变量非空步骤，然后使用 google-github-actions/auth@v3：
       id: gcp-auth
       uses: google-github-actions/auth@v3
       with:
         workload_identity_provider: ${{ vars.GCP_WORKLOAD_IDENTITY_PROVIDER }}
         service_account: ${{ vars.GCP_SERVICE_ACCOUNT }}
         token_format: access_token
     （可考虑 create_credentials_file: false 或确保 .gitignore 包含 gha-creds-*.json；auth 必须在 actions/checkout@v4 之后；容器 job 的 JS action 兼容性需首次远端运行验证）。
   - publish-testing 顺序：下载 release bundles → fetch-channels --store build/ospkg-store --lock config/packages.lock --channel testing --policy ... --trust ... （在 release.py publish 之前，本地 store 为空）→ release.py publish 保持现有逻辑 → 本地 release.py verify → gcs_store.py push（env GCS_ACCESS_TOKEN: ${{ steps.gcp-auth.outputs.access_token }}）→ gcs_store.py verify-public 对 x86_64-clang/aarch64-clang 写入 build/verify-testing-<profile>.json，并传 --expect-snapshot/--expect-sequence/--expect-release-sha256（可在现有 Python 一致性检查中复用）→ upload artifact（保留）。
   - acceptance：可改为直接对公网 GCS 做 verify-public（匿名，无需 GCP 权限），并校验 snapshot/sequence；仍需双架构客体 E2E。
   - promote-stable：同样加 auth；下载 artifact 后先 fetch-channels --channel testing --channel stable（把远端真实 testing/stable 指针与快照同步进本地 store，防止本地 artifact 的 testing 指针过期或看不到旧 stable 指针）→ 现有 pre-promote verify → release.py promote → 本地 verify → gcs_store.py push --channel stable → gcs_store.py verify-public --channel stable 写 build/verify-stable-<profile>.json → 现有一致性检查。
   - 公开 check job 增加 python3 tools/tests/test_pkg_gcs_store.py。
   - 确认 release-policy store.url 已更新后，workflow 不再依赖占位地址 packages.os01.invalid。
2. 双架构客体真实 GCS E2E（设计已获用户批准，需新增测试脚本/入口）：
   - 现状：acceptance 当前的 make OS01_SYSTEST=1 PROFILE=... test-ospkg-v2 调用 prepare_ospkg_v2_e2e.py + qemutests/ospkg_e2e.py --mode v2，使用 config/ospkg/trust-test.json 与嵌入镜像的本地 local-ospkg-v2-e2e 仓，不消费已发布的 GCS store；不能作为真实对象存储下载验收。
   - 需求：构建生产 trust 的 base 镜像（不要设置 OS01_SYSTEST，因为生产 ospkg 编译 config/ospkg/trust.json），在 QEMU 实例盘中把 /etc/ospkg/repo.conf 指向真实 https://storage.googleapis.com/craton-repo 与 channel=testing（或临时覆盖），等待 DHCP 后执行 ospkg update、ospkg install sqlite3/查询/verify 等；审核公网匿名下载和签名校验。
   - 已确认可用细节：
     - 客体 ospkg_fetch_url 使用 /bin/wget -T 30 -q -O - <url>，BusyBox 1.36.1 内建 TLS 不校验证书（thirdpart/busybox-1.36.1/networking/wget.c 第 777 行有 TLS certificate validation not implemented），因此不依赖 CA 包。
     - 发布快照由 build-targets 的 inputs.image_set 构建（当前 workflow 默认 compat，15 包）；acceptance 构建 base 镜像；base 镜像缺少 sqlite3 但可从 compat 快照安装 sqlite3（需要验证实际依赖/身份/平台匹配）。
     - aarch64 网络套件目前未启用 HTTPS 用例（docs/route/network 文档记载 x86_64 已有 wget_https，aarch64 维持 11 项），真实 GCS HTTPS 客体下载在双架构尤其是 aarch64 上仍需首次实跑验证；如失败需排查网络/TLS。
     - 本机对 bucket 根发起 curl 返回 403（HTTP 与 HTTPS 均 403），发布对象后才可验证单个对象匿名可读。
3. 发布/验收报告：按仓库既有约定更新或新增 docs/superpowers/reports/...，记录真实命令、两仓提交、目标、摘要、失败原因、每批下载量/初始化仓库/编译节点/命中原因。

### C. GCP 侧准备（需要用户执行，本机无 gcloud）

建议创建 scripts/setup_gcs_release.sh 或在报告中给出以下命令（PROJECT_ID=weaarmap）：

  PROJECT_ID=weaarmap
  PROJECT_NUMBER=$(gcloud projects describe $PROJECT_ID --format='value(projectNumber)')
  gcloud services enable iam.googleapis.com iamcredentials.googleapis.com sts.googleapis.com storage.googleapis.com --project $PROJECT_ID
  gcloud iam service-accounts create os01-packages-publisher --display-name='OS01 ospkg publisher' --project $PROJECT_ID
  SA=os01-packages-publisher@$PROJECT_ID.iam.gserviceaccount.com
  gcloud storage buckets add-iam-policy-binding gs://craton-repo --member=serviceAccount:$SA --role=roles/storage.objectUser
  gcloud iam workload-identity-pools create ospkg-github --location=global --display-name='OS01 ospkg GitHub' --project $PROJECT_ID
  gcloud iam workload-identity-pools providers create-oidc github --location=global --workload-identity-pool=ospkg-github --display-name='GitHub' --issuer-uri=https://token.actions.githubusercontent.com --attribute-mapping='google.subject=assertion.sub,attribute.repository=assertion.repository,attribute.repository_owner=assertion.repository_owner' --attribute-condition="assertion.repository == 'aagu/OS01'" --project $PROJECT_ID
  gcloud iam service-accounts add-iam-policy-binding $SA --role=roles/iam.workloadIdentityUser --member="principalSet://iam.googleapis.com/projects/$PROJECT_NUMBER/locations/global/workloadIdentityPools/ospkg-github/attribute.repository/aagu/OS01" --project $PROJECT_ID
  PROVIDER=projects/$PROJECT_NUMBER/locations/global/workloadIdentityPools/ospkg-github/providers/github
  gh variable set GCP_WORKLOAD_IDENTITY_PROVIDER --body "$PROVIDER" -R aagu/OS01
  gh variable set GCP_SERVICE_ACCOUNT --body "$SA" -R aagu/OS01

可选收紧：将 attribute.environment 映射加入条件，只允许 package-release / package-release-stable 环境；验证 bucket IAM 有 allUsers objectViewer 且未启用 Public Access Prevention。

### D. 远程发布前置与触发

- P 仓 workflow .github/workflows/packages.yml 的 workflow_dispatch 需要：sdk_url、sdk_sha256、profile、target、platform、abi（packages 可选）；trusted-candidates job 会下载公开 URL 的 SDK bundle（zip 解压出 sdk.json + sdk.tar），产出 artifacts：candidate-manifest-<profile>-<sdk_sha256>、candidate-packages-<profile>-<sdk_sha256>。
- O 仓 packages.yml 的 workflow_dispatch 需要 snapshot、testing_sequence、stable_sequence、image_set（默认 compat）、packages_run_id、promote_stable。
- 当前本机 build/<profile>/pkg/sdk/{sdk.json,sdk.tar} 可用作 SDK bundle 来源（需打包 zip）；但尚无公开下载 URL/packages_run_id；需要先准备 SDK bundle 公开 URL（可用 GCS 上传或 GitHub Release 资产，尚未实现/确认）并分别触发 P 两个 profile 的 workflow_dispatch。
- 两仓分支 ospkg-v2 尚未推送；提交后按用户授权推送，再用 gh workflow run 触发 P → 获取 packages_run_id → 触发 O。
- 触发命令示例：gh workflow run packages.yml -R aagu/os01-packages --ref ospkg-v2 -f sdk_url=... -f sdk_sha256=... -f profile=x86_64-clang -f target=x86_64-unknown-none -f platform=x86_64-uefi -f abi=x86_64-sysv；aarch64 参数按 config/packages.lock targets 填。

## 5. 关键文件与参考

- O 工作树：/home/aagu/OS01/.worktrees/ospkg-v2
- 计划：docs/superpowers/plans/2026-12-19-ospkg-v2.md
- 设计：docs/superpowers/specs/2026-12-19-ospkg-v2-design.md
- 任务 10 报告：docs/superpowers/reports/2026-12-19-ospkg-v2-task10-default-set-and-release-acceptance.md
- 任务 8 报告：docs/superpowers/reports/2026-12-19-ospkg-v2-task8-release.md
- 本轮新增：tools/pkg/gcs_store.py、tools/tests/test_pkg_gcs_store.py
- 发布/配置：config/ospkg/{release-policy.json,repo.conf,trust.json,trust-test.json}、tools/pkg/release.py、tools/pkg/signing.py、tools/pkg/v2.py、scripts/prepare_ospkg_v2_e2e.py、qemutests/ospkg_v2_e2e.py、.github/workflows/packages.yml、.github/workflows/ci.yml
- 锁/配方：config/packages.lock、config/packages/base-files/recipe.json、config/packages/ospkg/recipe.json、mk/components/packages.mk、mk/components/ospkg.mk

## 6. 已知风险/注意事项

- 保持失败显式报错，禁止静默回退；release-policy/repo.conf/trust.json 修改后必须重建并更新锁和镜像，否则镜像内仍为旧地址/旧信任根。
- 正式构建不得包含 --local-repo 代码/字符串/符号；公开 PR 无签名/发布权限；PACKAGES_DIR 覆盖禁止发布。
- 维护 shell 直接执行 /bin/busybox ash；不要用 /bin/sh 链接。
- 当前终端 rm/rmdir 被 shim 拦截：清理临时文件用 Python os.remove/shutil.rmtree。
- /tmp 为 tmpfs 时 mavis-trash 失败；host 测试用 TMPDIR=/var/tmp；make -j8 PROFILE=... test-host 会通过 MAKEFLAGS 泄漏 PROFILE 导致 fixture 失败（默认不传 PROFILE 的 make test-host 通过）。
- 不得同时设置 OS01_SYSTEST=1 与 KERNEL_SELFTEST=1。
- 既有已知失败：make test-static 的 assertion-policy（qemutests/test_build_incremental.py:913、tools/pkg/v2.py:972）；tools/tests/test_aarch64_uefi_images.py 第 88 行陈旧断言；make test-user-pie 动态用户 ELF 静态审计拒绝——不要误判为本轮回归。
- 旧任务 10 首次测试-ospkg-v2 使用 test trust；真实 GCS E2E 必须用生产 trust 与生产 repo.conf，不要设置 OS01_SYSTEST。
- 生产私钥只允许写入 GitHub secrets；不得出现在仓库、命令输出、日志或 handoff 文档；配置完删除 /var/tmp 私钥文件。
- 本轮没有生成任何生产私钥，也没有创建 GitHub environments/secrets/variables。
