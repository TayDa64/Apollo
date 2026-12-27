export interface D1Result<T = Record<string, unknown>> {
  results: T[];
  success: boolean;
  meta?: Record<string, unknown>;
}

export interface D1PreparedStatement {
  bind(...values: unknown[]): D1PreparedStatement;
  first<T = Record<string, unknown>>(colName?: string): Promise<T | null>;
  all<T = Record<string, unknown>>(): Promise<D1Result<T>>;
  run(): Promise<D1Result>;
}

export interface D1Database {
  prepare(query: string): D1PreparedStatement;
}

export interface KVNamespaceLike {
  get(key: string, type?: "text" | "json"): Promise<unknown>;
}

export interface AuthEnv {
  AUTH_DB: D1Database;
  APOLLO_LICENSES?: KVNamespaceLike;
  AUTH_ORIGIN?: string;
  DEFAULT_RETURN_URL?: string;
  COOKIE_DOMAIN?: string;
  ALLOWED_ORIGINS?: string;
  AUTH_COOKIE_SECRET?: string;
  GOOGLE_CLIENT_ID?: string;
  GOOGLE_CLIENT_SECRET?: string;
  GITHUB_CLIENT_ID?: string;
  GITHUB_CLIENT_SECRET?: string;
}

export interface UserRow {
  id: string;
  email: string;
  email_verified: number;
  display_name: string;
  avatar_url: string | null;
  password_hash: string | null;
  password_salt: string | null;
  created_at: string;
  updated_at: string;
}

export interface LicenseRow {
  id: string;
  app_id: string;
  license_key_masked: string;
  tier: string;
  linked_at: string;
}
