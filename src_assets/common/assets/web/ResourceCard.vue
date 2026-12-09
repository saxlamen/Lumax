<template>
    <div class="card">
        <div class="card-body">
            <h2>{{ $t('resource_card.resources') }}</h2>
            <div class="d-flex flex-wrap gap-2 mt-4">
                <a class="btn btn-secondary" href="https://github.com/saxlamen/Lumax" target="_blank">
                  <SimpleIcon icon="GitHub" :size="18" class="icon"></SimpleIcon>
                  {{ $t('resource_card.github_repo') }}
                </a>
                <a class="btn btn-info" href="https://github.com/saxlamen/Lumax#readme" target="_blank">
                  <BookOpen :size="18" class="icon"></BookOpen>
                  {{ $t('resource_card.documentation') }}
                </a>
                <a class="btn btn-primary" href="https://github.com/saxlamen/Lumax/issues" target="_blank">
                  <AlertCircle :size="18" class="icon"></AlertCircle>
                  {{ $t('resource_card.report_issue') }}
                </a>
                <a class="btn btn-warning" href="https://ko-fi.com/saxcave" target="_blank">
                  <Heart :size="18" class="icon"></Heart>
                  {{ $t('resource_card.support_kofi') }}
                </a>
            </div>
        </div>
    </div>
    <!-- Legal -->
    <div class="card mt-4">
        <div class="card-body">
            <h2>{{ $t('resource_card.legal') }}</h2>
            <p>{{ $t('resource_card.legal_desc') }}</p>
            <div class="d-flex flex-wrap gap-2 mt-4">
                <a class="btn btn-danger" href="https://github.com/saxlamen/Lumax/blob/main/LICENSE"
                    target="_blank">
                  <FileText :size="18" class="icon"></FileText>
                  {{ $t('resource_card.license') }}
                </a>
                <a class="btn btn-danger" href="https://github.com/saxlamen/Lumax/blob/main/NOTICE"
                    target="_blank">
                  <AlertCircle :size="18" class="icon"></AlertCircle>
                  {{ $t('resource_card.third_party_notice') }}
                </a>
            </div>
        </div>
    </div>
</template>

<script>
import {
  AlertCircle,
  BookOpen,
  FileText,
  Heart,
} from '@lucide/vue'
import SimpleIcon from './SimpleIcon.vue'

export default {
  props: {
    installedVersionNotStable: {
      type: Boolean,
      default: false
    }
  },
  components: {
    SimpleIcon,
    AlertCircle,
    BookOpen,
    FileText,
    Heart,
  },
}
</script>
