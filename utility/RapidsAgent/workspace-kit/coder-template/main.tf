terraform {
  required_providers {
    coder = { source = "coder/coder", version = ">= 2.0.0" }
    kubernetes = { source = "hashicorp/kubernetes", version = ">= 2.20.0" }
  }
}
data "coder_workspace" "me" {}
variable "tenant_id" { type = string }
variable "user_id" { type = string }
variable "agent_id" { type = string }
variable "memory_id" { type = string }
variable "config_profile" { type = string }
variable "kubernetes_namespace" { type = string }
resource "coder_agent" "main" {
  arch = "amd64"
  os   = "linux"
}
module "code-server" {
  source = "registry.coder.com/modules/code-server/coder"
  version = ">= 1.0.0"
  agent_id = coder_agent.main.id
  order = 1
}
resource "kubernetes_pod" "workspace" {
  metadata {
    name = "coder-${lower(data.coder_workspace.me.id)}"
    namespace = var.kubernetes_namespace
    labels = { "ramf.rapidsagent.local/tenant" = lower(var.tenant_id), "ramf.rapidsagent.local/user" = lower(var.user_id), "ramf.rapidsagent.local/agent" = lower(var.agent_id) }
  }
  spec {
    service_account_name = "ramf-workspace"
    security_context { run_as_non_root = true }
    container {
      name  = "dev"
      image = "codercom/enterprise-base:ubuntu"
      command = ["sh", "-c", coder_agent.main.init_script]
      env {
        name = "CODER_AGENT_TOKEN"
        value = coder_agent.main.token
      }
      env {
        name = "RAMF_TENANT_ID"
        value = var.tenant_id
      }
      env {
        name = "RAMF_USER_ID"
        value = var.user_id
      }
      env {
        name = "RAMF_AGENT_ID"
        value = var.agent_id
      }
      env {
        name = "RAMF_MEMORY_ID"
        value = var.memory_id
      }
      env {
        name = "RAMF_CONFIG_PROFILE"
        value = var.config_profile
      }
      env {
        name = "POD_NAME"
        value_from {
          field_ref {
            field_path = "metadata.name"
          }
        }
      }
      env {
        name = "POD_NAMESPACE"
        value_from {
          field_ref {
            field_path = "metadata.namespace"
          }
        }
      }
      env {
        name = "POD_UID"
        value_from {
          field_ref {
            field_path = "metadata.uid"
          }
        }
      }
      resources {
        requests = { cpu = "500m", memory = "1Gi" }
        limits   = { cpu = "4", memory = "16Gi" }
      }
      security_context {
        allow_privilege_escalation = false
        capabilities { drop = ["ALL"] }
      }
    }
  }
}
