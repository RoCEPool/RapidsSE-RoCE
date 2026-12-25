# V0.8.0 Workspace Integrated Release Notes

## Added

- Independent `workspace_integration` package for Coder and Kubernetes.
- Fail-closed Coder workspace lifecycle with compensating deletion.
- Kubernetes Namespace, ResourceQuota, default-deny NetworkPolicy and non-token ServiceAccount renderer.
- Public `rapids.agent-runtime-gateway/1.0` boundary in Core.
- Exact Tenant/User/Agent/Memory Instance binding and durable binding recovery.
- Separate real and simulation Config profiles.
- 20-user/40-Agent workspace acceptance simulation.
- Module boundary manifest for core and workspace.

## Unchanged

- Existing Excel acceptance templates and actual/simulation page semantics.
- Agent Memory Core APIs, five memory types, Context Pack and Deadline behavior.
- the metadata database, object-store and RMDP Secure E2E requirements.

## Real-environment limitation

The included result is a simulation of the integration control logic. A real PASS requires an accessible Coder deployment, Kubernetes cluster, configured the metadata database/VectorFS Core and GPU runtime evidence. The package does not convert simulated workspace events into actual evidence.
